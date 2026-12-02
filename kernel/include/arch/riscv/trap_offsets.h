/* 约定异常现场各寄存器的偏移，使汇编与 C 使用一致的布局。 */

#ifndef EASTOS_TRAP_OFFSETS_H
#define EASTOS_TRAP_OFFSETS_H
/* x[0..31] 在 0..255 字节；以下布局由 C 静态断言共同验证。 */
#define TF_SEPC 256
#define TF_SSTATUS 264
#define TF_SCAUSE 272
#define TF_STVAL 280
#define TF_SIZE 288
#endif
