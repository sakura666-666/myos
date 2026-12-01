#ifndef EASTOS_TRAP_H
#define EASTOS_TRAP_H
#include <kernel/types.h>
#include <arch/riscv/trap_offsets.h>
struct trap_frame { u64 x[32], sepc, sstatus, scause, stval; };
_Static_assert(sizeof(struct trap_frame) == TF_SIZE, "trap frame size mismatch");
_Static_assert(__builtin_offsetof(struct trap_frame, sepc) == TF_SEPC, "sepc offset mismatch");
_Static_assert(__builtin_offsetof(struct trap_frame, sstatus) == TF_SSTATUS, "sstatus offset mismatch");
_Static_assert(__builtin_offsetof(struct trap_frame, scause) == TF_SCAUSE, "scause offset mismatch");
_Static_assert(__builtin_offsetof(struct trap_frame, stval) == TF_STVAL, "stval offset mismatch");
void trap_init(void);
void trap_dispatch(struct trap_frame *frame);
void trap_entry(void);
#endif
