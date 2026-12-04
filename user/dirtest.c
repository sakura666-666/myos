/* 目录验收：mkdir、多级路径、目录内文件读写、unlink。 */
typedef unsigned long word;

static char buf[64] = {1};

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
    int ok = call1(16, (word)"/d") == 0;      /* mkdir /d */
    ok &= call1(16, (word)"/d/sub") == 0;     /* mkdir /d/sub */

    long fd = call1(4, (word)"/d/a");         /* create /d/a */
    ok &= fd >= 3;
    ok &= call3(1, (word)fd, (word)"hello", 5) == 5;
    ok &= call1(6, (word)fd) == 0;

    fd = call1(13, (word)"/d/a");             /* open existing */
    ok &= fd >= 3;
    for (unsigned i = 0; i < sizeof(buf); ++i) buf[i] = 0;
    ok &= call3(5, (word)fd, (word)buf, 5) == 5;
    ok &= buf[0] == 'h' && buf[4] == 'o';
    ok &= call1(6, (word)fd) == 0;

    ok &= call1(14, (word)"/d/a") == 0;       /* unlink */
    ok &= call1(13, (word)"/d/a") < 0;

    fd = call1(4, (word)"/d/sub/b");          /* nested file */
    ok &= fd >= 3;
    ok &= call3(1, (word)fd, (word)"ok\n", 3) == 3;
    ok &= call1(6, (word)fd) == 0;

    call1(2, ok ? 37 : 1);
    __builtin_unreachable();
}
