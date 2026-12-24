#ifndef VEX_VEXC_FORMAT_H
#define VEX_VEXC_FORMAT_H

#include <stdint.h>

#define VEX_COMP_MAGIC_0 'V'
#define VEX_COMP_MAGIC_1 'E'
#define VEX_COMP_MAGIC_2 'X'
#define VEX_COMP_MAGIC_3 'C'
#define VEX_COMP_VERSION_MAJOR 0u
#define VEX_COMP_VERSION_MINOR 2u

#define VEX_SIG_MAGIC_0 'V'
#define VEX_SIG_MAGIC_1 'X'
#define VEX_SIG_MAGIC_2 'S'
#define VEX_SIG_MAGIC_3 'G'
#define VEX_SIG_ALG_ED25519 1u
#define VEX_SIG_TRAILER_BYTES 108u

#define VEX_CUNIT_HAS_STRUCT      (1u << 0u)
#define VEX_CUNIT_IS_SCALAR       (1u << 1u)
#define VEX_CUNIT_IS_FINAL        (1u << 2u)
#define VEX_CUNIT_IS_ABSTRACT     (1u << 3u)
#define VEX_CUNIT_IS_PACKED       (1u << 4u)
#define VEX_CUNIT_IS_PRIMITIVE    (1u << 5u)
#define VEX_CUNIT_INHERITS_STRUCT (1u << 6u)
#define VEX_CUNIT_IS_CLOSEABLE    (1u << 7u)
#define VEX_CUNIT_IS_DOCUMENT     (1u << 8u)
#define VEX_CUNIT_HAS_DOCS        (1u << 9u)
#define VEX_CUNIT_HAS_LINES       (1u << 10u)
#define VEX_CUNIT_HAS_ANNT        (1u << 11u)

#define VEX_CFN_PRIVATE     (1u << 0u)
#define VEX_CFN_INTERNAL    (1u << 1u)
#define VEX_CFN_EXTERN      (1u << 2u)
#define VEX_CFN_CONSTRUCT   (1u << 3u)
#define VEX_CFN_HAS_SELF    (1u << 4u)
#define VEX_CFN_NO_ALLOC    (1u << 5u)
#define VEX_CFN_PROVED_SAFE (1u << 6u)
#define VEX_CFN_INTRINSIC   (1u << 7u)
#define VEX_CFN_DISCRETE    (1u << 8u)
#define VEX_CFN_SCRUB_FRAME (1u << 9u)
#define VEX_CFN_DECONSTRUCT (1u << 10u)
#define VEX_CFN_ABSTRACT    (1u << 11u)
#define VEX_CFN_VARIADIC    (1u << 12u)
#define VEX_CFN_EXPORT      (1u << 13u)
#define VEX_CFN_LAMBDA      (1u << 14u)
#define VEX_CFN_REFLECT     (1u << 15u)

#define VEX_CFLD_SLICE    (1u << 0u)
#define VEX_CFLD_PRIVATE  (1u << 1u)
#define VEX_CFLD_FINAL    (1u << 2u)
#define VEX_CFLD_INTERNAL (1u << 3u)
#define VEX_CFLD_ATOMIC   (1u << 4u)
#define VEX_CFLD_FN       (1u << 5u)

#define VEX_CPARAM_SLICE     (1u << 0u)
#define VEX_CPARAM_SELF      (1u << 1u)
#define VEX_CPARAM_VARIADIC  (1u << 2u)
#define VEX_CPARAM_SECURE    (1u << 3u)
#define VEX_CPARAM_TRANSIENT (1u << 4u)
#define VEX_CPARAM_BOUNDED   (1u << 5u)

#define VEX_CREG_SLICE         (1u << 0u)
#define VEX_CREG_SECURE        (1u << 1u)
#define VEX_CREG_TRANSIENT     (1u << 2u)
#define VEX_CREG_SCRUB_ON_KILL (1u << 3u)
#define VEX_CREG_PAGED         (1u << 4u)

#define VEX_CIFLAG_PROVED_BOUNDS  (1u << 0u)
#define VEX_CIFLAG_PROVED_SLICE   (1u << 1u)
#define VEX_CIFLAG_PROVED_DIV     (1u << 2u)
#define VEX_CIFLAG_PROVED_SHIFT   (1u << 3u)
#define VEX_CIFLAG_PROVED_NULL    (1u << 4u)
#define VEX_CIFLAG_PROVED_LIVE    (1u << 5u)
#define VEX_CIFLAG_ASSERT_TRAPPED (1u << 6u)

#define VEX_CAP_NONE    (0ULL)
#define VEX_CAP_SYS     (1ULL << 0u)
#define VEX_CAP_THREAD  (1ULL << 1u)
#define VEX_CAP_IO      (1ULL << 2u)
#define VEX_CAP_NET     (1ULL << 3u)
#define VEX_CAP_GPU     (1ULL << 4u)
#define VEX_CAP_WINDOW  (1ULL << 5u)
#define VEX_CAP_CONTROL (1ULL << 6u)
#define VEX_CAP_ALL     (0x7FULL)

#define VEX_CAP_BIT_SYS     0u
#define VEX_CAP_BIT_THREAD  1u
#define VEX_CAP_BIT_IO      2u
#define VEX_CAP_BIT_NET     3u
#define VEX_CAP_BIT_GPU     4u
#define VEX_CAP_BIT_WINDOW  5u
#define VEX_CAP_BIT_CONTROL 6u

#define VEX_CAP_OP_SYS_OS_NAME        0x0100u
#define VEX_CAP_OP_SYS_ARCH           0x0101u
#define VEX_CAP_OP_SYS_CPU_COUNT      0x0102u
#define VEX_CAP_OP_SYS_PAGE_SIZE      0x0103u
#define VEX_CAP_OP_SYS_NANO_TIME      0x0104u
#define VEX_CAP_OP_SYS_MILLIS         0x0105u
#define VEX_CAP_OP_SYS_ENV            0x0106u
#define VEX_CAP_OP_SYS_HAS_GPU        0x0107u
#define VEX_CAP_OP_SYS_HAS_RAYTRACING 0x0108u

#define VEX_CAP_OP_IO_FILE_EXISTS     0x0200u
#define VEX_CAP_OP_IO_FILE_READ_ALL   0x0201u
#define VEX_CAP_OP_IO_FILE_WRITE_ALL  0x0202u
#define VEX_CAP_OP_IO_PROC_SPAWN      0x0210u
#define VEX_CAP_OP_IO_PROC_READ       0x0211u
#define VEX_CAP_OP_IO_PROC_WRITE      0x0212u
#define VEX_CAP_OP_IO_PROC_WAIT       0x0213u
#define VEX_CAP_OP_IO_PROC_CLOSE      0x0214u

#define VEX_CAP_OP_THREAD_CURRENT_ID  0x0300u
#define VEX_CAP_OP_THREAD_SLEEP_MS    0x0301u

#define VEX_CAP_OP_GPU_IS_AVAILABLE     0x0400u
#define VEX_CAP_OP_GPU_DEVICE_CREATE    0x0401u
#define VEX_CAP_OP_GPU_DEVICE_DESTROY   0x0402u
#define VEX_CAP_OP_GPU_DEVICE_NAME      0x0403u
#define VEX_CAP_OP_GPU_WAIT_IDLE        0x0404u
#define VEX_CAP_OP_GPU_BUFFER_ALLOC     0x0405u
#define VEX_CAP_OP_GPU_BUFFER_FREE      0x0406u
#define VEX_CAP_OP_GPU_BUFFER_SIZE      0x0407u
#define VEX_CAP_OP_GPU_BUFFER_WRITE     0x0408u
#define VEX_CAP_OP_GPU_BUFFER_READ      0x0409u
#define VEX_CAP_OP_GPU_PIPELINE_DESTROY 0x040Au
#define VEX_CAP_OP_GPU_DISPATCH_1D      0x040Bu

#define VEX_OP_NOP_VAL               0x00u
#define VEX_OP_CONST_I64_VAL         0x01u
#define VEX_OP_CONST_F64_VAL         0x02u
#define VEX_OP_CONST_STR_VAL         0x03u
#define VEX_OP_CONST_BOOL_VAL        0x04u
#define VEX_OP_CONST_NULL_VAL        0x05u
#define VEX_OP_MOV_VAL               0x06u

#define VEX_OP_ADD_VAL               0x10u
#define VEX_OP_SUB_VAL               0x11u
#define VEX_OP_MUL_VAL               0x12u
#define VEX_OP_DIV_VAL               0x13u
#define VEX_OP_MOD_VAL               0x14u
#define VEX_OP_BAND_VAL              0x15u
#define VEX_OP_BOR_VAL               0x16u
#define VEX_OP_BXOR_VAL              0x17u
#define VEX_OP_SHL_VAL               0x18u
#define VEX_OP_SHR_VAL               0x19u
#define VEX_OP_NEG_VAL               0x1Au
#define VEX_OP_NOT_VAL               0x1Bu
#define VEX_OP_BNOT_VAL              0x1Cu
#define VEX_OP_BIT_WINDOW_VAL        0x1Du

#define VEX_OP_CMP_EQ_VAL            0x20u
#define VEX_OP_CMP_NEQ_VAL           0x21u
#define VEX_OP_CMP_LT_VAL            0x22u
#define VEX_OP_CMP_LTE_VAL           0x23u
#define VEX_OP_CMP_GT_VAL            0x24u
#define VEX_OP_CMP_GTE_VAL           0x25u
#define VEX_OP_AND_VAL               0x26u
#define VEX_OP_OR_VAL                0x27u

#define VEX_OP_CAST_VAL              0x30u
#define VEX_OP_BITCAST_VAL           0x31u

#define VEX_OP_GET_FIELD_VAL         0x40u
#define VEX_OP_SET_FIELD_VAL         0x41u
#define VEX_OP_ALLOC_OBJ_VAL         0x42u
#define VEX_OP_DECONSTRUCT_VAL       0x43u
#define VEX_OP_ALLOC_SLICE_VAL       0x44u
#define VEX_OP_INDEX_GET_VAL         0x45u
#define VEX_OP_INDEX_SET_VAL         0x46u
#define VEX_OP_SLICE_SUB_VAL         0x47u
#define VEX_OP_SLICE_LEN_VAL         0x48u
#define VEX_OP_GET_MODVAR_VAL        0x49u
#define VEX_OP_SET_MODVAR_VAL        0x4Au
#define VEX_OP_SECURE_ALLOC_VAL      0x4Bu
#define VEX_OP_SECURE_READ_VAL       0x4Cu
#define VEX_OP_SECURE_WRITE_VAL      0x4Du
#define VEX_OP_SECURE_WIPE_VAL       0x4Eu
#define VEX_OP_RANGE_MAKE_VAL        0x4Fu

#define VEX_OP_CALL_LOCAL_VAL        0x50u
#define VEX_OP_CALL_EXTERN_VAL       0x51u
#define VEX_OP_CALL_CLASS_VAL        0x52u
#define VEX_OP_CALL_BUILTIN_VAL      0x53u
#define VEX_OP_ARG_VAL               0x54u
#define VEX_OP_CALL_CAP_VAL          0x55u
#define VEX_OP_GPU_FROM_DISCRETE_VAL 0x56u
#define VEX_OP_CALL_INDIRECT_VAL     0x57u
#define VEX_OP_CONST_FN_VAL          0x58u
#define VEX_OP_RANGE_START_VAL       0x59u
#define VEX_OP_RANGE_END_VAL         0x5Au

#define VEX_OP_LABEL_VAL             0x60u
#define VEX_OP_JMP_VAL               0x61u
#define VEX_OP_BR_IF_FALSE_VAL       0x62u

#define VEX_OP_RET_VAL               0x70u
#define VEX_OP_RET_VOID_VAL          0x71u
#define VEX_OP_TRAP_VAL              0x72u

#define VEX_DECON_OBJ       0u
#define VEX_DECON_SLICE     1u
#define VEX_DECON_SECURE    2u
#define VEX_DECON_TRANSIENT 3u
#define VEX_DECON_STRING    4u
#define VEX_DECON_PAGED     5u

#define VEX_STR_BUF_MAGIC   0x56585354524200FFULL

#endif
