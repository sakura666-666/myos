/* 操作 16550 串口寄存器，供控制台发送和接收字符。 */

#include <drivers/uart.h>
#include <kernel/types.h>
#include <platform/qemu_virt.h>
enum { RBR_THR_DLL = 0, IER_DLM = 1, FCR = 2, LCR = 3, LSR = 5 };
static volatile u8 *const regs = (volatile u8 *)PLATFORM_UART_BASE;
void uart_init(void) {
    regs[IER_DLM] = 0;       /* 不启用中断；先使用轮询。 */
    regs[LCR] = 0x80;
    regs[RBR_THR_DLL] = 3;
    regs[IER_DLM] = 0;
    regs[LCR] = 0x03;        /* 8 位数据、无校验、1 停止位。 */
    regs[FCR] = 0x07;
}
void uart_putc(char c) {
    while (!(regs[LSR] & 0x20)) { }
    regs[RBR_THR_DLL] = (u8)c;
}
int uart_getc(void) {
    return (regs[LSR] & 1) ? (int)regs[RBR_THR_DLL] : -1;
}
