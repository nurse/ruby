/* Windows SDK 26100+, Windows 11 22H2+ (I/O Ring write entry point).
 * cl /nologo /std:c17 /W4 /O2 /MT ioring-pos.c kernel32.lib
 * Measure, do not assume, how each operation affects the file position.
 * The only files we use are created by GetTempFileNameW in TEMP.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <ioringapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>
#include <share.h>

#define SHARE (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#define RW (GENERIC_READ | GENERIC_WRITE)
#define CHECK(x) do { if (!(x)) fail(#x, GetLastError(), __LINE__); } while (0)
#define HR(x) do { HRESULT hresult_ = (x); if (hresult_ != S_OK) \
    fail(#x, (DWORD)hresult_, __LINE__); } while (0)
enum mode { SYNC, CRT, ASYNC, UNCACHED };
enum method { CLASSIC, RAW, REGISTERED };
enum action { READ_ONE, WRITE_ONE, SHORT_READ };
static const char *modes[] = { "sync", "crt", "overlapped", "unbuffered" };
static const char *methods[] = { "win32", "raw", "registered" };
static const char *actions[] = { "read", "write", "short" };
static int tested, failed;

static void fail(const char *what, DWORD error, int line)
{
    fprintf(stderr, "line=%d error=0x%08lx %s\n", line, error, what);
    ExitProcess(2); /* never release an in-flight request's buffer */
}

static LONGLONG seek_to(HANDLE h, LONGLONG offset, DWORD origin)
{
    LARGE_INTEGER off, pos;
    off.QuadPart = offset;
    CHECK(SetFilePointerEx(h, off, &pos, origin));
    return pos.QuadPart;
}

static IORING_CQE finish(HIORING ring, UINT_PTR tag)
{
    UINT32 submitted = 0;
    IORING_CQE q = {0};
    HR(SubmitIoRing(ring, 1, 15000, &submitted));
    CHECK(submitted == 1);
    HR(PopIoRingCompletion(ring, &q));
    CHECK(q.UserData == tag);
    return q;
}

static void trial(enum mode kind, enum method how, enum action op, IORING_VERSION version)
{
    const DWORD unit = kind == UNCACHED ? 4096 : 1;
    const DWORD size = 16 * unit;
    const DWORD start = 7 * unit;
    const DWORD offset = (op == READ_ONE ? 2 : op == WRITE_ONE ? 4 : 14) * unit;
    const DWORD length = op == SHORT_READ ? 4 * unit : unit;
    const DWORD actual = op == SHORT_READ ? 2 * unit : unit;
    BYTE *mem = VirtualAlloc(NULL, 40 * unit, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(mem != NULL);
    BYTE *data = mem, *buf = mem + 16 * unit, *check = mem + 24 * unit;
    WCHAR dir[MAX_PATH + 1], path[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH + 1, dir), done = 0;
    CHECK(n && n <= MAX_PATH && GetTempFileNameW(dir, L"ir", 0, path));
    HANDLE seed = CreateFileW(path, RW, SHARE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(seed != INVALID_HANDLE_VALUE);
    for (DWORD i = 0; i < 16; i++) memset(data + i * unit, "0123456789abcdef"[i], unit);
    CHECK(WriteFile(seed, data, size, &done, NULL) && done == size);
    if (kind == UNCACHED) CHECK(FlushFileBuffers(seed));
    CHECK(CloseHandle(seed));
    int fd = -1;
    HANDLE h, dup;
    if (kind == CRT) {
        CHECK(_wsopen_s(&fd, path, _O_BINARY | _O_RDWR, _SH_DENYNO, 0) == 0);
        h = (HANDLE)_get_osfhandle(fd);
    }
    else {
        DWORD flags = kind == ASYNC ? FILE_FLAG_OVERLAPPED :
                      kind == UNCACHED ? FILE_FLAG_NO_BUFFERING : FILE_ATTRIBUTE_NORMAL;
        h = CreateFileW(path, RW, SHARE, NULL, OPEN_EXISTING, flags, NULL);
    }
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup,
                          0, FALSE, DUPLICATE_SAME_ACCESS));
    HIORING ring = NULL;
    IORING_HANDLE_REF file = IoRingHandleRefFromHandle(h);
    IORING_BUFFER_REF buffer = IoRingBufferRefFromPointer(buf);
    if (how != CLASSIC) {
        IORING_CREATE_FLAGS flags = {0};
        HR(CreateIoRing(version, flags, 8, 16, &ring));
        CHECK(IsIoRingOpSupported(ring, op == WRITE_ONE ? IORING_OP_WRITE : IORING_OP_READ));
        if (how == REGISTERED) {
            HR(BuildIoRingRegisterFileHandles(ring, 1, &h, 1));
            IORING_CQE reg = finish(ring, 1);
            HR(reg.ResultCode);
            IORING_HANDLE_REF registered = IoRingHandleRefFromIndex(0);
            file = registered;
        }
    }
    if (op == WRITE_ONE) memset(buf, '#', unit);
    CHECK(seek_to(h, start, FILE_BEGIN) == start);
    CHECK(seek_to(dup, 0, FILE_CURRENT) == start);
    HRESULT result = S_OK;
    ULONG_PTR bytes = 0;
    if (how == CLASSIC) {
        OVERLAPPED ov = {0};
        ov.Offset = offset;
        ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        CHECK(ov.hEvent != NULL);
        BOOL ok = op == WRITE_ONE ? WriteFile(h, buf, length, &done, &ov)
                                  : ReadFile(h, buf, length, &done, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING)
            ok = GetOverlappedResult(h, &ov, &done, TRUE);
        CHECK(ok);
        bytes = done;
        CHECK(CloseHandle(ov.hEvent));
    }
    else {
        if (op == WRITE_ONE)
            HR(BuildIoRingWriteFile(ring, file, buffer, length, offset,
                                    FILE_WRITE_FLAGS_NONE, 2, IOSQE_FLAGS_NONE));
        else
            HR(BuildIoRingReadFile(ring, file, buffer, length, offset, 2, IOSQE_FLAGS_NONE));
        IORING_CQE q = finish(ring, 2);
        result = q.ResultCode;
        bytes = q.Information;
    }
    /* No restoring seek. Both queries have zero displacement. */
    LONGLONG pos = seek_to(h, 0, FILE_CURRENT);
    LONGLONG other = seek_to(dup, 0, FILE_CURRENT);
    BOOL valid = result == S_OK && bytes == actual && other == pos;
    const char *where = pos == start ? "kept" :
                        pos == offset + actual ? "advanced" : "other";
    if (op == WRITE_ONE) memset(data + offset, '#', unit);
    else if (memcmp(buf, data + offset, actual)) valid = FALSE;
    int next = '-';
    if (kind != ASYNC) {
        done = 0;
        CHECK(ReadFile(dup, check, unit, &done, NULL));
        next = done ? check[0] : '~'; /* ~ denotes EOF */
        if (pos < 0 || pos > size || (pos == size ? done != 0 :
            (pos + unit > size || done != unit || memcmp(check, data + pos, unit))))
            valid = FALSE;
    }
    if (ring) HR(CloseIoRing(ring));
    CHECK(CloseHandle(dup));
    if (fd >= 0) CHECK(_close(fd) == 0);
    else CHECK(CloseHandle(h));
    HANDLE verify = CreateFileW(path, GENERIC_READ, SHARE, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(verify != INVALID_HANDLE_VALUE);
    CHECK(ReadFile(verify, check, size, &done, NULL));
    if (done != size || memcmp(data, check, size)) valid = FALSE;
    CHECK(CloseHandle(verify));
    CHECK(DeleteFileW(path));
    if (how == CLASSIC && pos != (kind == ASYNC ? start : offset + actual)) valid = FALSE;
    printf("case v=%d %s %s %s start=%lu off=%lu len=%lu hr=0x%08lx bytes=%llu "
           "pos=%lld dup=%lld next=%c %s %s\n", (int)version, modes[kind], methods[how],
           actions[op], start, offset, length, (DWORD)result, (unsigned long long)bytes,
           pos, other, next, where, valid ? "ok" : "ERROR");
    CHECK(VirtualFree(mem, 0, MEM_RELEASE));
    tested++;
    if (!valid) failed++;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    IORING_CAPABILITIES caps = {0};
    HR(QueryIoRingCapabilities(&caps));
    printf("MaxVersion=%d features=0x%x\n", (int)caps.MaxVersion, (unsigned)caps.FeatureFlags);
    const IORING_VERSION versions[] = { IORING_VERSION_1, IORING_VERSION_3, IORING_VERSION_4 };
    for (int m = SYNC; m <= UNCACHED; ++m) {
        for (int op = READ_ONE; op <= SHORT_READ; ++op) {
            if (m == UNCACHED && op == SHORT_READ) continue;
            trial((enum mode)m, CLASSIC, (enum action)op, IORING_VERSION_INVALID);
            for (size_t v = 0; v < sizeof(versions)/sizeof(versions[0]); ++v) {
                if (versions[v] > caps.MaxVersion ||
                    (versions[v] < IORING_VERSION_3 && op == WRITE_ONE)) continue;
                trial((enum mode)m, RAW, (enum action)op, versions[v]);
                trial((enum mode)m, REGISTERED, (enum action)op, versions[v]);
            }
        }
    }
    printf("SUMMARY tested=%d errors=%d\n", tested, failed);
    return failed || caps.MaxVersion < IORING_VERSION_3;
}
