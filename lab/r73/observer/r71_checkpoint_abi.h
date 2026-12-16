/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef R71_CHECKPOINT_ABI_H
#define R71_CHECKPOINT_ABI_H
/* Byte-array wire ABI; do not send a native C struct. All integers LE. */
#define R71_PROC_PATH "/proc/r71_checkpoint"
#define R71_ARM_LENGTH 72
#define R71_ARM_VERSION 2
#define R71_ARM_MAX_NS 5000000000ULL
#define R71_RECORD_LENGTH 16
#define R71_RECORD_MAGIC 0x71
#define R71_RECORD_VERSION 1
#define R71_SDAM_OFFSET 0x6d
#define R71_MODULE_NONE 0
#define R71_MODULE_UNKNOWN 65535
#define R71_RESULT_PENDING (-32768)
#define R71_RESULT_UNREPRESENTABLE (-32767)
#define R71_EVENT_ARMED 1
#define R71_EVENT_EXEC_OK 2
#define R71_EVENT_FINIT_ENTER 3
#define R71_EVENT_FINIT_RETURN 4
#define R71_EVENT_FIRST_ERROR 5
#define R71_EVENT_EXHAUSTED 6
#define R71_EVENT_ARM_ENTERED 7 /* provider pinned, exact d1 confirmed; before activation */
#define R71_EVENT_ARM_ACTIVE 8 /* r71_activate() published armed=true */
#define R71_EVENT_ARM_FAILED 9 /* window owned, arm failed; result = -errno */
#define R71_EVENT_EXEC_UNARMED 10 /* PID1 /init exec success while in the ARM_FAILED state */
/* EOWNERDEAD: write() returns -130 for every owned arm failure and never otherwise. */
#define R71_ARM_ERRNO_OWNED 130
#define R71_FLAG_EXEC_OK 0x01
#define R71_FLAG_FILE_ID 0x02
#define R71_FLAG_INTERNAL_ID 0x04
#define R71_FLAG_OVERLAP 0x08
#define R71_FLAG_GAP 0x10
#define R71_FLAG_EXHAUSTED 0x20
#define R71_FLAG_FIRST_ERROR 0x40
#define R71_FLAG_UNREPRESENTABLE 0x80
#endif
