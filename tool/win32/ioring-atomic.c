/* Windows SDK 26100+. Build with cl /std:c17 /W4 /O2 /MT ioring-atomic.c
 * Two reads, one SubmitIoRing, one duplicate handle on another thread.
 * A sequential read racing a true pread must return '7' and leave pos=8.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ioringapi.h>
#include <stdio.h>

#define CHECK(x) do { if (!(x)) die(#x, GetLastError(), __LINE__); } while (0)
#define HR(x) do { HRESULT hr_ = (x); if (hr_ != S_OK) die(#x, (DWORD)hr_, __LINE__); } while (0)
enum { ROUNDS = 10000, LOCK_ROUNDS = 1000 };
static HANDLE file, peer;
static volatile LONG state; /* 0 idle, 1 read, 2 done, 3 stop */
static CRITICAL_SECTION lock;
static BYTE observed;
static int guarded;
static unsigned pauses;

static void die(const char *expr, DWORD err, int line)
{
    fprintf(stderr, "line=%d error=0x%08lx %s\n", line, err, expr);
    ExitProcess(2);
}

static LONGLONG seek(HANDLE h, LONGLONG offset, DWORD origin)
{
    LARGE_INTEGER in, out;
    in.QuadPart = offset;
    CHECK(SetFilePointerEx(h, in, &out, origin));
    return out.QuadPart;
}

static void read_next(void)
{
    DWORD n = 0;
    CHECK(ReadFile(peer, &observed, 1, &n, NULL) && n == 1);
}

static LONG spin(LONG a, LONG b)
{
    for (unsigned i = 1; ; i++) {
        LONG s = InterlockedCompareExchange(&state, 0, 0);
        if (s != a && s != b) return s;
        if ((i % 2048) == 0) SwitchToThread();
        else YieldProcessor();
    }
}

static DWORD WINAPI reader(void *arg)
{
    (void)arg;
    for (;;) {
        LONG s = spin(0, 2);
        if (s == 3) return 0;
        CHECK(s == 1);
        for (unsigned i = 0; i < pauses; i++) YieldProcessor();
        if (guarded) EnterCriticalSection(&lock);
        read_next();
        if (guarded) LeaveCriticalSection(&lock);
        InterlockedExchange(&state, 2);
    }
}

static void start_reader(int protect, unsigned delay)
{
    guarded = protect;
    pauses = delay;
    InterlockedExchange(&state, 1);
}

/* A reads at 2. B attempts to restore 7 using a zero-byte read at 7
 * or a one-byte read at 6. Neither is intended as a general seek. */
enum scenario { ALONE, EARLY, RACE };
static int pair(HIORING ring, UINT32 len, enum scenario mode, unsigned delay)
{
    BYTE a = 0, b = 0;
    IORING_HANDLE_REF ref = IoRingHandleRefFromHandle(file);
    IORING_BUFFER_REF ba = IoRingBufferRefFromPointer(&a);
    IORING_BUFFER_REF bb = IoRingBufferRefFromPointer(&b);
    CHECK(seek(file, 7, FILE_BEGIN) == 7);
    LONGLONG saved = seek(file, 0, FILE_CURRENT);
    CHECK(saved == 7);
    HR(BuildIoRingReadFile(ring, ref, ba, 1, 2, 1, IOSQE_FLAGS_NONE));
    HRESULT built = BuildIoRingReadFile(ring, ref, bb, len,
        (UINT64)saved - len, 2, IOSQE_FLAGS_DRAIN_PRECEDING_OPS);
    UINT32 count = built == S_OK ? 2 : 1, submitted = 0;
    if (mode == EARLY) read_next(); /* after snapshot, before submit */
    if (mode == RACE) start_reader(0, delay);
    HR(SubmitIoRing(ring, count, 15000, &submitted));
    CHECK(submitted == count);
    IORING_CQE done[3] = {0};
    for (UINT32 i = 0; i < count; i++) {
        IORING_CQE q = {0};
        HR(PopIoRingCompletion(ring, &q));
        CHECK(q.UserData >= 1 && q.UserData <= count && !done[q.UserData].UserData);
        done[q.UserData] = q;
    }
    if (mode == RACE) CHECK(spin(1, 1) == 2);
    HR(done[1].ResultCode);
    CHECK(done[1].Information == 1 && a == '2');
    LONGLONG pos = seek(file, 0, FILE_CURRENT);
    CHECK(seek(peer, 0, FILE_CURRENT) == pos);
    if (mode != RACE) {
        printf("%s B_len=%u submitted=%u B_build=0x%08lx B_cqe=0x%08lx "
               "B_bytes=%llu peer=%c final=%lld\n",
               mode == ALONE ? "single" : "between-save-and-submit", len,
               submitted, (DWORD)built, (DWORD)(count == 2 ? done[2].ResultCode : E_PENDING),
               (unsigned long long)done[2].Information, mode == ALONE ? '-' : observed, pos);
    }
    if (built != S_OK || done[2].ResultCode != S_OK) {
        CHECK(mode == ALONE && !len);
        return -1;
    }
    CHECK(done[2].Information == len && (!len || b == '6'));
    return (int)pos;
}

static void try_batch(IORING_VERSION v, UINT32 len)
{
    HIORING ring;
    IORING_CREATE_FLAGS flags = {0};
    HR(CreateIoRing(v, flags, 8, 16, &ring));
    printf("ring=%d\n", (int)v);
    int alone = pair(ring, len, ALONE, 0);
    if (alone == 7) {
        int early = pair(ring, len, EARLY, 0);
        CHECK(observed == '7' && early == 7);
        unsigned fine = 0, lost = 0, middle = 0, other = 0;
        for (unsigned i = 0; i < ROUNDS; ++i) {
            int p = pair(ring, len, RACE, i % 80);
            if (observed == '7' && p == 8) ++fine;
            else if (observed == '7' && p == 7) ++lost;
            else if (observed == '3' && p == 7) ++middle;
            else {
                if (!other) printf("other example peer=%c final=%d\n", observed, p);
                ++other;
            }
        }
        printf("concurrent ring=%d B_len=%u trials=%d peer7_end8=%u peer7_end7=%u "
               "peer3_end7=%u other=%u\n", (int)v, len, ROUNDS, fine, lost, middle, other);
    }
    else CHECK(!len);
    HR(CloseIoRing(ring));
}

/* Positive control: a lock shared by the two users of this file object. */
static void try_lock(void)
{
    for (unsigned i = 0; i < LOCK_ROUNDS; i++) {
        CHECK(seek(file, 7, FILE_BEGIN) == 7);
        start_reader(1, 0);
        if (i & 1) CHECK(spin(1, 1) == 2);
        EnterCriticalSection(&lock);
        LONGLONG saved = seek(file, 0, FILE_CURRENT);
        OVERLAPPED ov = {0};
        ov.Offset = 2;
        DWORD n = 0;
        BYTE c = 0;
        CHECK(ReadFile(file, &c, 1, &n, &ov) && n == 1 && c == '2');
        CHECK(seek(file, saved, FILE_BEGIN) == saved);
        LeaveCriticalSection(&lock);
        CHECK(spin(1, 1) == 2);
        CHECK(observed == '7' && seek(file, 0, FILE_CURRENT) == 8);
    }
    printf("shared-lock trials=%d peer7_end8=%d\n", LOCK_ROUNDS, LOCK_ROUNDS);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    WCHAR dir[MAX_PATH + 1], path[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH + 1, dir);
    CHECK(n && n <= MAX_PATH && GetTempFileNameW(dir, L"ir", 0, path));
    file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ |
        FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE);
    CHECK(WriteFile(file, "0123456789abcdef", 16, &n, NULL) && n == 16);
    CHECK(DuplicateHandle(GetCurrentProcess(), file, GetCurrentProcess(), &peer,
                          0, FALSE, DUPLICATE_SAME_ACCESS));
    InitializeCriticalSection(&lock);
    HANDLE worker = CreateThread(NULL, 0, reader, NULL, 0, NULL);
    CHECK(worker);
    IORING_CAPABILITIES caps;
    HR(QueryIoRingCapabilities(&caps));
    CHECK(caps.MaxVersion >= IORING_VERSION_3);
    try_batch(IORING_VERSION_3, 0);
    try_batch(IORING_VERSION_3, 1);
    if (caps.MaxVersion >= IORING_VERSION_4) {
        try_batch(IORING_VERSION_4, 0);
        try_batch(IORING_VERSION_4, 1);
    }
    try_lock();
    InterlockedExchange(&state, 3);
    CHECK(WaitForSingleObject(worker, 10000) == WAIT_OBJECT_0);
    CHECK(CloseHandle(worker));
    DeleteCriticalSection(&lock);
    CHECK(CloseHandle(peer));
    CHECK(CloseHandle(file));
    CHECK(DeleteFileW(path));
    puts("SUMMARY all completions and controls checked");
    return 0;
}
