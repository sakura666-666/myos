/* 定义切换时保存的 CPU 上下文，与上下文切换汇编配套。 */

#ifndef EASTOS_RISCV_CONTEXT_H
#define EASTOS_RISCV_CONTEXT_H
#include <kernel/types.h>
/* 仅保存 ABI 中的被调用者保存寄存器；调度器未来使用。 */
struct cpu_context { u64 ra, sp, s[12]; };
void arch_context_switch(struct cpu_context *old, const struct cpu_context *next);
#endif
