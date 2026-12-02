/* 声明控制台字符输入输出接口。 */

#ifndef EASTOS_CONSOLE_H
#define EASTOS_CONSOLE_H
void console_init(void);
void console_putc(char c);
void console_write(const char *text);
int console_getc(void);
#endif
