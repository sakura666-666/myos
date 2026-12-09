#ifdef EASTOS_COMPARE_RAW
#include <drivers/block/compare_disk.h>
#endif
/* 解析内核监视器命令，将 run、test、halt 等输入分派给对应子系统。 */

#include <console/monitor.h>
#include <kernel/config.h>
#include <console/console.h>
#include <console/printk.h>
#include <debug/selftest.h>
#include <lib/panic.h>
#include <arch/riscv/csr.h>
#include <boot/info.h>
#include <loader/observe.h>
#include <compat/stubs.h>
#include <mm/page.h>
#include <mm/mem_bench.h>
#include <mm/vm.h>
#include <proc/proc_profile.h>
#include <drivers/block/disk_bench.h>
#include <platform/power.h>
#include <lib/string.h>
static void explain_run(const char *name) {
    struct loader_counts counts = {0};
    loader_observe(&counts);
    i64 result = user_run_disk(name);
    loader_observe(NULL);
    printk("[explain] program=%s result=%ld\n", name, result);
    printk("[archive] lookups=%lu cache_hits=%lu headers_read=%lu\n",
           counts.lookups, counts.cache_hits, counts.archive_headers);
    printk("[elf] sectors_read=%lu images_loaded=%lu\n", counts.elf_sectors, counts.loaded);
}

/* 把串口输入的一条完整命令分派给对应子系统。 */
static void execute(char *line) {
    if (!strcmp(line, "help"))
        printk("help info mem fsinfo test trap run <hello|file.elf> explain <file.elf> checkpoint <path> restore <path> unwrite <path> recoveras <source> <new-path> schedbench <cpu|blocking> membench <alloc|mixed|sequential> procbench <file.elf> memreclaim memobserve <file.elf> memobserve-single <file.elf> diskbench <seq|rand4|rand8|mixed|soak> halt\n");
    else if (strlen(line) > 11 && !memcmp(line, "checkpoint ", 11))
        printk("[checkpoint] result=%d\n", vfs_checkpoint(line + 11));
    else if (strlen(line) > 8 && !memcmp(line, "unwrite ", 8))
        printk("[unwrite] result=%d\n", vfs_unwrite(line + 8));
    else if (strlen(line) > 8 && !memcmp(line, "restore ", 8))
        printk("[restore] result=%d\n", vfs_recover(line + 8, NULL));
    else if (strlen(line) > 10 && !memcmp(line, "recoveras ", 10)) {
        char *source = line + 10, *dest = source;
        while (*dest && *dest != ' ') ++dest;
        if (!*dest || !dest[1]) printk("usage: recoveras <source> <new-path>\n");
        else {
            *dest++ = 0;
            printk("[recoveras] result=%d\n", vfs_recover(source, dest));
        }
    }
    else if (!strcmp(line, "explain") || !strcmp(line, "explain "))
        printk("usage: explain <file.elf>\n");
    else if (strlen(line) > 8 && !memcmp(line, "explain ", 8))
        explain_run(line + 8);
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
    else if (!strcmp(line, "fsinfo")) vfs_info();
    else if (!strcmp(line, "test")) selftest_run();
#ifdef EASTOS_COMPARE_RAW
    else if (strlen(line) > 8 && !memcmp(line, "cmpdisk ", 8))
        compare_disk_benchmark(line + 8);
#endif
    else if (!strcmp(line, "schedbench cpu")) user_sched_benchmark(false);
    else if (!strcmp(line, "schedbench blocking")) user_sched_benchmark(true);
    else if (strlen(line) > 10 && !memcmp(line, "procbench ", 10))
        user_proc_benchmark(line + 10);
    else if (!strcmp(line, "membench alloc")) mem_allocator_benchmark();
    else if (!strcmp(line, "membench mixed")) user_mem_fault_benchmark("memory.elf");
    else if (!strcmp(line, "membench sequential")) user_mem_fault_benchmark("memseq.elf");
    else if (!strcmp(line, "memreclaim")) user_mem_reclaim_check();
    else if (strlen(line) > 11 && !memcmp(line, "memobserve ", 11))
        user_mem_observe(line + 11, false);
    else if (strlen(line) > 18 && !memcmp(line, "memobserve-single ", 18))
        user_mem_observe(line + 18, true);
    else if (strlen(line) > 10 && !memcmp(line, "diskbench ", 10))
        disk_benchmark(line + 10);
    else if (!strcmp(line, "trap")) { arch_breakpoint(); printk("[trap] returned to monitor\n"); }
    else if (!strcmp(line, "halt")) { printk("[power] shutdown\n"); platform_shutdown(); }
    else if (*line) printk("unknown command: %s (try help)\n", line);
}
/* 累积串口字符，到行尾才把命令交给解析器。 */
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
