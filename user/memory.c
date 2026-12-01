typedef unsigned long word;
static volatile word initial=37;
static volatile word values[4096];
static long call(word number,word arg) {
    register word a0 asm("a0")=arg;
    register word a7 asm("a7")=number;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return a0;
}
void _start(void) {
    long pid=call(7,0);
    int ok=initial==37;
    long first=0, second=0;
    if (pid==1) {
        first=call(8,(word)"memory.elf");
        second=call(8,(word)"memory.elf");
        ok &= first>0 && second>first;
    }
    initial=pid;
    for (unsigned i=0;i<4096;i+=512) {
        ok &= values[i]==0;
        values[i]=pid+i;
    }
    call(10,10);
    for (unsigned i=0;i<4096;i+=512) ok &= values[i]==(word)pid+i;
    ok &= initial==(word)pid;
    if (pid==1) { ok &= call(9,first)==37; ok &= call(9,second)==37; }
    call(2,ok ? 37 : 1);
    __builtin_unreachable();
}
