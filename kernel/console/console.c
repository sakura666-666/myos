/* 内核控制台字符输入输出，连接上层监视器与底层串口。 */

#include <console/console.h>
#include <drivers/uart.h>
void console_init(void) { uart_init(); }
void console_putc(char c) {
    if (c == '\n') uart_putc('\r');
    uart_putc(c);
}
void console_write(const char *text) { while (*text) console_putc(*text++); }
int console_getc(void) { return uart_getc(); }
