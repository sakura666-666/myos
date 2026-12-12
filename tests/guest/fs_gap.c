/* 首次启动追加 X，宿主损坏最新 inode 后重启，检查同块及跨块扩展。 */
typedef unsigned long word;
enum { WRITE = 1, EXIT = 2, OPEN = 4, READ = 5, CLOSE = 6, SEEK = 25 };

static long call(word nr, word x, word y, word z) {
    register word a0 asm("a0") = x, a1 asm("a1") = y, a2 asm("a2") = z, a7 asm("a7") = nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return (long)a0;
}

static long exercise(const char *path, long offset) {
    long fd = call(OPEN, (word)path, 0, 0);
    char data[2];
    if (fd < 3) return -1;
    long n = call(READ, fd, (word)data, sizeof(data));
    if (n == 0) {
        if (call(WRITE, fd, (word)"A", 1) != 1 ||
            call(WRITE, fd, (word)"X", 1) != 1) return -1;
    } else if (n != 1 || data[0] != 'A' || call(SEEK, fd, offset, 0) != offset ||
               call(WRITE, fd, (word)"Z", 1) != 1) return -1;
    return call(CLOSE, fd, 0, 0) ? -1 : n;
}

void _start(void) {
    long n = exercise("/near", 2);
    long m = exercise("/far", 4096);
    call(EXIT, n >= 0 && m == n ? 37 : 99, 0, 0);
    for (;;) {}
}
