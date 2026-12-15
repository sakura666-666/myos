/* 早期启动代码，设置进入主管态内核所需的机器状态。 */

#include <arch/riscv/csr.h>
#include <boot/info.h>
#include <kernel/compiler.h>
#include <kernel/main.h>

/* 唯一的 M-mode C 入口。此后内核运行于 S-mode，分页尚未开启。 */
/* 建立机器态启动环境并移交主管态内核，之后的常规初始化从 kernel_main 继续。 */
NORETURN void boot_start(u64 hart_id, uptr dtb_address) {
    if (!hart_id) {
        boot_info.hart_id = hart_id;
        boot_info.dtb_address = dtb_address;
    }
    csr_write(mie, 0);
    csr_write(sie, 0);
    csr_write(satp, 0);
    /* 用 TOR PMP 区域允许 S-mode 访问当前物理地址空间。 */
    csr_write(pmpaddr0, ~0UL >> 2);
    csr_write(pmpcfg0, 0x0f);
    csr_write(medeleg, 0xffffUL);
    csr_write(mideleg, (1UL << 1) | (1UL << 5) | (1UL << 9));
    csr_write(mcounteren, 7);
    csr_write(scounteren, 7);
    u64 status = csr_read(mstatus);
    status &= ~(MSTATUS_MPP_MASK | MSTATUS_MIE | MSTATUS_MPIE);
    status |= MSTATUS_MPP_S;
    csr_write(mstatus, status);
    extern void mtimer_init(void);
    mtimer_init();
    extern void secondary_main(void);
    csr_write(mepc, hart_id ? (uptr)secondary_main : (uptr)kernel_main);
    __asm__ volatile("mret" ::: "memory");
    __builtin_unreachable();
}
