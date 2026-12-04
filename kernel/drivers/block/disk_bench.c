/* QD1 VirtIO benchmark on a signature-guarded disposable scratch disk. */
#include <drivers/block/disk_bench.h>
#include <console/printk.h>
#include <kernel/error.h>
#include <lib/string.h>
#include <mm/page.h>
#include <mm/vm.h>
#include <proc/process.h>

_Static_assert(DISKBENCH_FIRST - 1 >= SWAP_SECTOR(USER_TASK_LIMIT, 0),
               "benchmark signature and data must be beyond the swap range");
enum { BINS = 33, READ = 0, WRITE = 1, DIRS = 2, WINDOWS = 8 };
enum { SECTOR_BYTES = 512, SAMPLE_COUNT = 1024, SMALL_BYTES = 4096,
       SMALL_SLOTS = DISKBENCH_COUNT / (SMALL_BYTES / SECTOR_BYTES),
       SEQ_SLOTS = DISKBENCH_COUNT / (PAGE_BLOCK_SIZE / SECTOR_BYTES) };
_Static_assert(SEQ_SLOTS * 2 == SAMPLE_COUNT, "two sequential sweeps per direction");
_Static_assert(SMALL_SLOTS <= 65536, "permutation indices fit in u16");
_Static_assert((SMALL_SLOTS & (SMALL_SLOTS - 1)) == 0, "random region mask");

struct latency { u64 n, bytes, min, max, sum; u32 bins[BINS]; };
struct report { u64 ticks; struct latency op[DIRS]; };
static struct report windows[WINDOWS], total;
/* Phases run separately and can share the same bounded index/generation storage. */
static u16 slots[SMALL_SLOTS];
static u64 checked_bytes, checksum;
static const char *stage;

static u64 tick(void) {
    u64 v;
    __asm__ volatile("rdtime %0" : "=r"(v) :: "memory");
    return v;
}

static void observe(struct latency *s, u64 delta, unsigned bytes) {
    unsigned b = delta != 0;
    for (u64 v = delta; v > 1 && b < BINS - 1; v >>= 1) ++b;
    ++s->bins[b];
    if (!s->n || delta < s->min) s->min = delta;
    if (!s->n || delta > s->max) s->max = delta;
    ++s->n;
    s->bytes += bytes;
    s->sum += delta;
}

static void merge(struct report *to, const struct report *from) {
    to->ticks += from->ticks;
    for (unsigned op = 0; op < DIRS; ++op) {
        struct latency *a = &to->op[op];
        const struct latency *b = &from->op[op];
        if (!b->n) continue;
        if (!a->n || b->min < a->min) a->min = b->min;
        if (b->max > a->max) a->max = b->max;
        a->n += b->n;
        a->bytes += b->bytes;
        a->sum += b->sum;
        for (unsigned i = 0; i < BINS; ++i) a->bins[i] += b->bins[i];
    }
}

static void percentile(const struct latency *s, unsigned divisor, u64 *low, u64 *high) {
    u64 rank = s->n - s->n / divisor;
    if (rank == s->n) { *low = *high = s->max; return; }
    u64 cumulative = 0;
    for (unsigned b = 0; b < BINS; ++b) {
        cumulative += s->bins[b];
        if (cumulative < rank) continue;
        u64 a = b ? 1UL << (b - 1) : 0;
        u64 z = b == BINS - 1 ? s->max : (1UL << b) - 1;
        *low = a < s->min ? s->min : a;
        *high = z > s->max ? s->max : z;
        return;
    }
    *low = *high = 0;
}

static void print_report(const char *name, const struct report *r) {
    printk("[diskbench-phase] phase=%s ticks=%lu\n", name, r->ticks);
    for (unsigned op = 0; op < DIRS; ++op) {
        const struct latency *s = &r->op[op];
        u64 p99_lo, p99_hi, p999_lo, p999_hi;
        percentile(s, 100, &p99_lo, &p99_hi);
        percentile(s, 1000, &p999_lo, &p999_hi);
        printk("[diskbench-op] phase=%s op=%s n=%lu bytes=%lu ticks=%lu min=%lu max=%lu sum=%lu "
               "p99_lo=%lu p99_hi=%lu p999_lo=%lu p999_hi=%lu\n", name, op == READ ? "read" : "write",
               s->n, s->bytes, s->sum, s->min, s->max, s->sum, p99_lo, p99_hi, p999_lo, p999_hi);
    }
}

static u64 pattern(u64 sector, unsigned generation, unsigned word) {
    return 0x9e3779b97f4a7c15UL * (1 + ((sector << 32) ^ ((u64)generation << 16) ^ word));
}

static void fill(u64 *buf, unsigned bytes, u64 sector, unsigned generation) {
    for (unsigned i = 0; i < bytes / sizeof(*buf); ++i) buf[i] = pattern(sector, generation, i);
}

static int verify(const u64 *buf, unsigned bytes, u64 sector, unsigned generation) {
    u64 h = checksum;
    for (unsigned i = 0; i < bytes / sizeof(*buf); ++i) {
        if (buf[i] != pattern(sector, generation, i)) return -K_EINVAL;
        h = (h ^ buf[i]) * 0x100000001b3UL;
    }
    checksum = h;
    checked_bytes += bytes;
    return 0;
}

static int operation(u64 *buf, unsigned direction, u64 sector, unsigned bytes,
                     unsigned generation, struct report *r) {
    bool write = direction == WRITE;
    if (write) fill(buf, bytes, sector, generation);
    u64 begin = r ? tick() : 0;
    int rc = diskbench_scratch_io(sector, buf, bytes, write);
    if (r) observe(&r->op[direction], tick() - begin, bytes);
    if (rc) { stage = write ? "write" : "read"; return rc; }
    if (!write && verify(buf, bytes, sector, generation)) { stage = "verify"; return -K_EINVAL; }
    return 0;
}

static u32 random_word(u32 *s) {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

static int sequential(u64 *buf) {
    u64 start = tick();
    for (unsigned sweep = 1; sweep <= 2; ++sweep) {
        for (unsigned d = WRITE;; d = READ) {
            for (unsigned i = 0; i < SEQ_SLOTS; ++i) {
                u64 sector = DISKBENCH_FIRST + i * (PAGE_BLOCK_SIZE / SECTOR_BYTES);
                int rc = operation(buf, d, sector, PAGE_BLOCK_SIZE, sweep, &total);
                if (rc) return rc;
            }
            if (d == READ) break;
        }
    }
    total.ticks = tick() - start;
    return 0;
}

static int random_io(u64 *buf, unsigned bytes) {
    unsigned sectors = bytes / SECTOR_BYTES;
    unsigned count = (unsigned)(DISKBENCH_COUNT / sectors);
    u32 seed = 0x84ad9db4U;
    for (unsigned i = 0; i < count; ++i) slots[i] = (u16)i;
    for (unsigned i = count - 1; i > 0; --i) {
        unsigned j = random_word(&seed) % (i + 1);
        u16 saved = slots[j]; slots[j] = slots[i]; slots[i] = saved;
    }
    u64 start = tick();
    for (unsigned d = WRITE;; d = READ) {
        for (unsigned i = 0; i < SAMPLE_COUNT; ++i) {
            u64 sector = DISKBENCH_FIRST + slots[i] * sectors;
            int rc = operation(buf, d, sector, bytes, 1, &total);
            if (rc) return rc;
        }
        if (d == READ) break;
    }
    total.ticks = tick() - start;
    return 0;
}

static int mixed(u64 *buf, bool soak) {
    enum { SMALL_SECTORS = SMALL_BYTES / SECTOR_BYTES, PER_GROUP = PAGE_BLOCK_SIZE / SMALL_BYTES };
    const u64 target = 50000000UL; /* Per soak window: at least 5 seconds at 10 MHz. */
    for (unsigned i = 0; i < SEQ_SLOTS; ++i) {
        u64 sector = DISKBENCH_FIRST + i * (PAGE_BLOCK_SIZE / SECTOR_BYTES);
        for (unsigned j = 0; j < PER_GROUP; ++j)
            fill(buf + j * (SMALL_BYTES / sizeof(*buf)), SMALL_BYTES, sector + j * SMALL_SECTORS, 0);
        int rc = diskbench_scratch_io(sector, buf, PAGE_BLOCK_SIZE, true);
        if (rc) { stage = "prepare"; return rc; }
    }
    memset(slots, 0, sizeof(slots));
    u32 seed = 0xa30d26f9U;
    for (unsigned w = 0; w < WINDOWS; ++w) {
        struct report *r = &windows[w];
        u64 start = tick();
        unsigned i = 0;
        do {
            unsigned index = random_word(&seed) & (SMALL_SLOTS - 1);
            unsigned d = i % 4 == 0 ? WRITE : READ;
            if (d == WRITE && !++slots[index]) { stage = "generation"; return -K_EINVAL; }
            u64 sector = DISKBENCH_FIRST + index * SMALL_SECTORS;
            int rc = operation(buf, d, sector, SMALL_BYTES, slots[index], r);
            if (rc) return rc;
            ++i;
        } while (soak ? (i % 4 != 0 || tick() - start < target) : i < SAMPLE_COUNT);
        r->ticks = tick() - start;
        merge(&total, r);
    }
    for (unsigned i = 0; i < SMALL_SLOTS; ++i) {
        if (!slots[i]) continue;
        int rc = operation(buf, READ, DISKBENCH_FIRST + i * SMALL_SECTORS, SMALL_BYTES, slots[i], NULL);
        if (rc) return rc;
    }
    return 0;
}

void disk_benchmark(const char *mode) {
    bool seq = !strcmp(mode, "seq"), soak = !strcmp(mode, "soak");
    bool mix = soak || !strcmp(mode, "mixed");
    unsigned small = !strcmp(mode, "rand4") ? 4096 : !strcmp(mode, "rand8") ? 8192 : 0;
    if (!seq && !mix && !small) {
        printk("[diskbench] FAIL case=invalid stage=argument code=%d\n", -K_EINVAL);
        return;
    }
    stage = "scratch";
    int rc = diskbench_open_scratch();
    u64 *buf = NULL;
    if (!rc) {
        stage = "allocate";
        buf = page_alloc_block();
        if (!buf) rc = -K_ENOMEM;
    }
    if (!rc) {
        memset(windows, 0, sizeof(windows));
        memset(&total, 0, sizeof(total));
        checked_bytes = 0;
        checksum = 0xcbf29ce484222325UL;
        rc = seq ? sequential(buf) : mix ? mixed(buf, soak) : random_io(buf, small);
    }
    if (buf) page_free_block(buf);
    diskbench_close_scratch();
    if (rc) {
        printk("[diskbench] FAIL case=%s stage=%s code=%d\n", mode, stage, rc);
        return;
    }
    if (mix) {
        char name[] = "mix01";
        for (unsigned i = 0; i < WINDOWS; ++i) {
            name[4] = '1' + i;
            print_report(name, &windows[i]);
        }
    }
    print_report(mix ? "mixall" : mode, &total);
    printk("[diskbench-verify] bytes=%lu checksum=%lu\n", checked_bytes, checksum);
    printk("[diskbench] PASS case=%s qd=1 sector=%lu sectors=%lu\n", mode, DISKBENCH_FIRST, DISKBENCH_COUNT);
}
