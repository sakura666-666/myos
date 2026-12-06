/* Compare an empty read with a real kernel copy into pageable memory. */
typedef unsigned long word;
static volatile unsigned char pages[96][4096] __attribute__((aligned(4096)));
static long call(word nr, word x, word y, word z) {
    register word a0 asm("a0")=x, a1 asm("a1")=y, a2 asm("a2")=z, a7 asm("a7")=nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a1),"r"(a2),"r"(a7) : "memory");
    return (long)a0;
}
void _start(void) {
    const char *path = "/read-probe";
    long fd = call(4,(word)path,0,0);
    if (fd < 0) goto fail;
#ifdef READBACK
    unsigned char value = 0xa5;
    if (call(1,fd,(word)&value,1)!=1 || call(6,fd,0,0)) goto fail;
    fd=call(4,(word)path,0,0);
    if (fd<0 || call(5,fd,(word)&pages[0][4095],20)!=1) goto fail;
    for (unsigned i=1;i<96;++i) if (pages[i][0]) goto fail;
    if (call(19,(word)pages[0],0,0)!=1 || pages[0][4095]!=value) goto fail;
#else
    for (unsigned i=0;i<96;++i)
        if (call(5,fd,(word)pages[i],1)!=0) goto fail;
    if (call(5,fd,0,1)>=0 || call(5,fd,0,0)!=0) goto fail;
#endif
    call(2,37,0,0);
fail:
    call(2,1,0,0);
    __builtin_unreachable();
}
