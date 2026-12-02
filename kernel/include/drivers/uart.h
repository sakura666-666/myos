/* 声明串口驱动接口，供控制台调用。 */

#ifndef EASTOS_UART_H
#define EASTOS_UART_H
void uart_init(void);
void uart_putc(char c);
int uart_getc(void); /* 无输入时返回 -1；当前为轮询驱动。 */
#endif
