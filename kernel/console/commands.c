#ifdef EASTOS_COMPARE_RAW
#include <drivers/block/compare_disk.h>
#endif
#include <console/monitor.h>
#include <kernel/config.h>
#include <console/console.h>
#include <console/printk.h>
#include <compat/stubs.h>
#include <debug/selftest.h>
#include <lib/panic.h>
#include <arch/riscv/csr.h>
#include <boot/info.h>
#include <mm/page.h>
#include <mm/vm.h>
#include <platform/power.h>
#include <lib/string.h>
static void execute(const char *line) {
    if (!strcmp(line, "help"))
        printk("help info mem vmstat fsstat test trap run <hello|file.elf> halt\n");
    else if (!strcmp(line, "run hello")) {
        i64 status = user_run_hello();
        printk("[run] exit=%ld\n", status);
    } else if (strlen(line) > 4 && !memcmp(line, "run ", 4)) {
        printk("[run] result=%ld\n", user_run_disk(line + 4));
    } else if (!strcmp(line, "info")) {
        printk(KERNEL_NAME " " KERNEL_VERSION " | RV64 | S-mode | one active hart\n");
        printk("hart=%lu dtb=%p (recorded, not parsed)\n", boot_info.hart_id,
               (void *)boot_info.dtb_address);
        printk("paging=%s; user=ELF; scheduler=round-robin; replacement=Clock; filesystem=disk\n", vm_enabled() ? "Sv39" : "OFF");
    } else if (!strcmp(line, "mem"))
        printk("free pages=%lu, page size=%lu, managed start=%p\n",
               page_free_count(), PAGE_SIZE, (void *)page_managed_begin());
    else if (!strcmp(line, "vmstat")) paging_stats_print();
    else if (!strcmp(line, "fsstat")) fs_stats_print();
    else if (!strcmp(line, "test")) selftest_run();
#ifdef EASTOS_COMPARE_RAW
    else if (strlen(line) > 8 && !memcmp(line, "cmpdisk ", 8))
        compare_disk_benchmark(line + 8);
#endif
    else if (!strcmp(line, "trap")) { arch_breakpoint(); printk("[trap] returned to monitor\n"); }
    else if (!strcmp(line, "halt")) { printk("[power] shutdown\n"); platform_shutdown(); }
    else if (*line) printk("unknown command: %s (try help)\n", line);
}
NORETURN void monitor_run(void) {
    char line[MONITOR_LINE_MAX]; usize length = 0;
    bool drop_line = false, last_was_cr = false;
    printk("[boot] ready\nType help for commands. This is a kernel monitor.\n");
    console_write("eastos> ");
    for (;;) {
        int c = console_getc();
        if (c < 0) continue; /* 中断尚未启用，此处故意使用轮询。 */
        if (c == '\n' && last_was_cr) { last_was_cr = false; continue; }
        last_was_cr = (c == '\r');
        if (c == '\r' || c == '\n') {
            console_putc('\n'); line[length] = '\0';
            if (drop_line) printk("input too long: entire command discarded\n");
            else execute(line);
            length = 0; drop_line = false; console_write("eastos> ");
        } else if (c == 8 || c == 127) {
            if (length && !drop_line) { --length; console_write("\b \b"); }
        } else if (c >= 32 && c < 127 && !drop_line) {
            if (length + 1 < sizeof(line)) { line[length++] = (char)c; console_putc((char)c); }
            else drop_line = true;
        }
    }
}
