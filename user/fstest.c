/* 文件系统验收：8 KiB 多块写、seek 读回、unlink、再创建。 */
typedef unsigned long word;

static char buf[1024] = {1};

static long call1(word n, word a) {
    register word a0 asm("a0") = a;
    register word a7 asm("a7") = n;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (long)a0;
}

static long call2(word n, word a, word b) {
    register word a0 asm("a0") = a;
    register word a1 asm("a1") = b;
    register word a7 asm("a7") = n;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a7) : "memory");
    return (long)a0;
}

static long call3(word n, word a, word b, word c) {
    register word a0 asm("a0") = a;
    register word a1 asm("a1") = b;
    register word a2 asm("a2") = c;
    register word a7 asm("a7") = n;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return (long)a0;
}

void _start(void) {
    for (unsigned i = 0; i < 1024; ++i) buf[i] = (char)(i & 0xff);

    long fd = call1(4, (word)"/big"); /* open or create */
    int ok = fd >= 3;
    for (unsigned p = 0; p < 8; ++p)
        ok &= call3(1, (word)fd, (word)buf, 1024) == 1024;
    ok &= call1(6, (word)fd) == 0;

    fd = call1(13, (word)"/big"); /* open existing */
    ok &= fd >= 3;
    ok &= call2(15, (word)fd, 4096) == 4096; /* seek */
    for (unsigned i = 0; i < 1024; ++i) buf[i] = 0;
    ok &= call3(5, (word)fd, (word)buf, 1024) == 1024;
    ok &= buf[0] == 0 && buf[1] == 1;
    ok &= call2(15, (word)fd, 0) == 0;
    ok &= call3(5, (word)fd, (word)buf, 1024) == 1024;
    ok &= buf[0] == 0 && buf[1] == 1;
    ok &= call1(6, (word)fd) == 0;

    ok &= call1(14, (word)"/big") == 0; /* unlink */
    ok &= call1(13, (word)"/big") < 0;

    fd = call1(4, (word)"/keep");
    ok &= fd >= 3;
    ok &= call3(1, (word)fd, (word)"ok", 2) == 2;
    ok &= call1(6, (word)fd) == 0;

    call1(2, ok ? 37 : 1);
    __builtin_unreachable();
}
