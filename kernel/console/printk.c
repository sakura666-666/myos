#include <stdarg.h>
#include <console/console.h>
#include <console/printk.h>
#include <kernel/types.h>
static void print_unsigned(u64 value, unsigned base) {
    char buf[32]; unsigned n = 0;
    do { buf[n++] = "0123456789abcdef"[value % base]; value /= base; } while (value);
    while (n) console_putc(buf[--n]);
}
void printk(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    while (*fmt) {
        if (*fmt != '%') { console_putc(*fmt++); continue; }
        ++fmt;
        bool wide = false;
        if (*fmt == 'l') { wide = true; ++fmt; }
        if (!*fmt) break;
        switch (*fmt++) {
        case '%': console_putc('%'); break;
        case 's': { const char *s = va_arg(ap, const char *); console_write(s ? s : "(null)"); break; }
        case 'c': console_putc((char)va_arg(ap, int)); break;
        case 'p': console_write("0x"); print_unsigned((uptr)va_arg(ap, void *), 16); break;
        case 'x': print_unsigned(wide ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int), 16); break;
        case 'u': print_unsigned(wide ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int), 10); break;
        case 'd': {
            i64 v = wide ? va_arg(ap, long) : va_arg(ap, int);
            if (v < 0) console_putc('-');
            print_unsigned(v < 0 ? 0UL - (u64)v : (u64)v, 10); break;
        }
        default: console_putc('?'); break;
        }
    }
    va_end(ap);
}
