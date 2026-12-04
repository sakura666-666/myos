/* EastOS: memory integrity and dirty-page regression, not a benchmark. */
typedef unsigned long word;

#define PAGE_BYTES 4096UL
#define WORDS_PER_PAGE (PAGE_BYTES / sizeof(word))
#define PAGES 96UL
#define SYS_WRITE 1UL
#define SYS_EXIT 2UL
#define SYS_MEMSWAPPED 19UL

static volatile word working[PAGES][WORDS_PER_PAGE] __attribute__((aligned(PAGE_BYTES)));

static long call(word nr, word arg) {
    register word a0 asm("a0") = arg;
    register word a7 asm("a7") = nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (long)a0;
}

static void write_line(const char *line, word len) {
    register word a0 asm("a0") = 1;
    register word a1 asm("a1") = (word)line;
    register word a2 asm("a2") = len;
    register word a7 asm("a7") = SYS_WRITE;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
}

static char *append(char *out, const char *str) {
    while (*str) *out++ = *str++;
    return out;
}

static char *hex_word(char *out, word value) {
    static const char digits[] = "0123456789abcdef";
    *out++ = '0';
    *out++ = 'x';
    for (unsigned bit = 8U * sizeof(word); bit != 0;) {
        bit -= 4;
        *out++ = digits[(value >> bit) & 15UL];
    }
    return out;
}

static __attribute__((noreturn)) void fail(const char *stage, word page,
                                           word offset, word expected, word actual) {
    char msg[200];
    char *end = append(msg, "[memreg] FAIL stage=");
    end = append(end, stage);
    end = hex_word(append(end, " page="), page);
    end = hex_word(append(end, " offset="), offset);
    end = hex_word(append(end, " expected="), expected);
    end = hex_word(append(end, " actual="), actual);
    *end++ = '\n';
    write_line(msg, (word)(end - msg));
    call(SYS_EXIT, 1);
    __builtin_unreachable();
}

static word pattern(word generation, word page, word offset_word) {
    word value = (generation << 48) | (page << 16) | offset_word;
    return (value ^ 0x123456789abcdef0UL) * 0x9e3779b97f4a7c15UL;
}

static void fill(volatile word *base, word generation, word page) {
    for (word i = 0; i != WORDS_PER_PAGE; ++i) base[i] = pattern(generation, page, i);
}

static void verify(const volatile word *base, const char *stage, word generation, word page) {
    for (word i = 0; i != WORDS_PER_PAGE; ++i) {
        word expected = pattern(generation, page, i), actual = base[i];
        if (actual != expected) fail(stage, page, i * sizeof(word), expected, actual);
    }
}

#ifdef MEMREG_DIRTY
static volatile word target[WORDS_PER_PAGE] __attribute__((aligned(PAGE_BYTES)));

static void force_swap(const char *stage, word generation) {
    long status = 0;
    for (word sweep = 0; sweep != 4; ++sweep) {
        for (word page = 0; page != PAGES; ++page) working[page][0] = generation + sweep + page;
        status = call(SYS_MEMSWAPPED, (word)target);
        if (status == 1) return;
        if (status < 0) break;
    }
    fail(stage, 0, 0, 1, (word)status);
}
#endif

void _start(void) {
#ifdef MEMREG_DIRTY
    fill(target, 1, 0);
    force_swap("swap-A", 1);
    verify(target, "read-A", 1, 0);
    fill(target, 2, 0);
    force_swap("swap-B", 2);
    verify(target, "read-B", 2, 0);
    static const char marker[] = "[memreg] PASS case=dirty cycles=2\n";
#else
    for (word p = 0; p != PAGES; ++p) fill(working[p], 1, p);
    long status = call(SYS_MEMSWAPPED, (word)working[0]);
    if (status != 1) fail("full-swap", 0, 0, 1, (word)status);
    for (word p = 0; p != PAGES; ++p) verify(working[p], "full-forward", 1, p);
    for (word p = PAGES; p != 0; --p) verify(working[p - 1], "full-reverse", 1, p - 1);
    static const char marker[] = "[memreg] PASS case=full pages=96 passes=2\n";
#endif
    write_line(marker, sizeof(marker) - 1);
    call(SYS_EXIT, 37);
    __builtin_unreachable();
}
