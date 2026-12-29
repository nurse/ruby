/* Host-side tests only. Run outside Ruby, on a previously verified layout. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "lowio-layout-common.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"Failed line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
#define ll_known local_data
#include "lowio-layout-data.h"
#undef ll_known
#define ll_known other_data
#include "other.h"
#undef ll_known
static struct ll_layout active;
#define ll_known active
typedef struct ll_prefix ioinfo;
static ioinfo **__pioinfo;
static size_t pioinfo_extra;
/* The exact two functions inserted by the boot patch. */
#include "boot-extract.inc"
static volatile LONG stop_work, cycles;
static unsigned __stdcall churn(void *unused)
{
    (void)unused;
    while (!InterlockedCompareExchange(&stop_work,0,0)) {
        int fd=_open("NUL",_O_BINARY|_O_RDONLY|_O_NOINHERIT);
        void *p=malloc(4096);
        if(fd<0 || !p || _close(fd)) return 1;
        memset(p,0x42,4096);
        free(p);
        InterlockedIncrement(&cycles);
    }
    return 0;
}
static int compare_ticks(const void *x,const void *y)
{
    LONGLONG a=*(const LONGLONG *)x,b=*(const LONGLONG *)y;
    return (a>b)-(a<b);
}
static void bench(int remote,int loaded)
{
    LONGLONG t[101];
    int i,n=remote?21:101;
    LARGE_INTEGER freq,a,b;
    LONG before=cycles;
    QueryPerformanceFrequency(&freq);
    active=remote?other_data:local_data;
    for(i=0;i<n;++i) {
        __pioinfo=NULL;
        QueryPerformanceCounter(&a);
        CHECK(ll_install());
        QueryPerformanceCounter(&b);
        t[i]=b.QuadPart-a.QuadPart;
        CHECK((unsigned char *)__pioinfo==(unsigned char *)GetModuleHandleW(L"ucrtbase.dll")+local_data.rva);
        CHECK(pioinfo_extra+sizeof(ioinfo)==local_data.stride);
    }
    qsort(t,n,sizeof(*t),compare_ticks);
    printf("TIME busy=%d path=%s iterations=%d median_us=%.2f max_us=%.2f parallel_cycles=%ld\n",
           loaded,remote?"child":"known",n,1e6*t[n/2]/freq.QuadPart,1e6*t[n-1]/freq.QuadPart,(long)(cycles-before));
}
struct request { int fd; HANDLE ready; __int64 pos; };
static unsigned __stdcall tell_thread(void *arg)
{
    struct request *r=arg;
    if (!SetEvent(r->ready)) return 1;
    r->pos=_lseeki64(r->fd,0,SEEK_CUR);
    return 0;
}
static void check_position(int fd,int second,int use_lock,const char *name)
{
    HANDLE file=(HANDLE)_get_osfhandle(fd);
    struct request req;
    DWORD got=0,wait;
    OVERLAPPED ov={0};
    HANDLE thread;
    uintptr_t p=ll_address((unsigned char *)GetModuleHandleW(L"ucrtbase.dll"),&local_data,fd);
    CRITICAL_SECTION *lock=(CRITICAL_SECTION *)p;
    LARGE_INTEGER old,now,zero;
    CHECK(p && _lseeki64(fd,7,SEEK_SET)==7);
    req.fd=second; req.pos=-1; req.ready=CreateEventW(NULL,TRUE,FALSE,NULL);
    CHECK(req.ready);
    zero.QuadPart=0; ov.Offset=2;
    if(use_lock) EnterCriticalSection(lock);
    CHECK(SetFilePointerEx(file,zero,&old,FILE_CURRENT) && old.QuadPart==7);
    CHECK(WriteFile(file,"X",1,&got,&ov) && got==1);
    CHECK(SetFilePointerEx(file,zero,&now,FILE_CURRENT) && now.QuadPart==3);
    thread=(HANDLE)_beginthreadex(NULL,0,tell_thread,&req,0,NULL);
    CHECK(thread && WaitForSingleObject(req.ready,5000)==WAIT_OBJECT_0);
    wait=WaitForSingleObject(thread,use_lock && fd==second ? 150:5000);
    CHECK(SetFilePointerEx(file,old,NULL,FILE_BEGIN));
    if(use_lock) LeaveCriticalSection(lock);
    CHECK(WaitForSingleObject(thread,5000)==WAIT_OBJECT_0);
    CloseHandle(thread); CloseHandle(req.ready);
    printf("POSITION %s before=%lld during=%lld returned_before_restore=%d observed=%lld\n",
           name,old.QuadPart,now.QuadPart,wait==WAIT_OBJECT_0,req.pos);
    if(use_lock && fd==second) CHECK(wait==WAIT_TIMEOUT && req.pos==7);
    else CHECK(wait==WAIT_OBJECT_0 && req.pos==3);
}
static void positions(void)
{
    WCHAR dir[MAX_PATH],path[MAX_PATH];
    int fd,other;
    HANDLE h,h2,map;
    DWORD error;
    DWORD len=GetTempPathW(MAX_PATH,dir);
    CHECK(len && len<MAX_PATH && GetTempFileNameW(dir,L"rbt",0,path));
    h=CreateFileW(path,GENERIC_WRITE,0,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    CHECK(h!=INVALID_HANDLE_VALUE);
    fd=_open_osfhandle((intptr_t)h,_O_WRONLY|_O_BINARY);
    CHECK(fd>=0 && _write(fd,"0123456789",10)==10);
    h2=ReOpenFile(h,GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,0);
    error=GetLastError();
    CHECK(h2==INVALID_HANDLE_VALUE);
    map=CreateFileMappingW(h,NULL,PAGE_READWRITE,0,0,NULL);
    printf("WRITE_ONLY ReOpenFile=%lu CreateFileMapping=%lu\n",error,GetLastError());
    CHECK(!map);
    other=_dup(fd);
    CHECK(other>=0);
    check_position(fd,fd,0,"no_shared_lock");
    check_position(fd,fd,1,"same_fd");
    check_position(fd,other,1,"duplicate_fd");
    CHECK(_close(other)==0 && _close(fd)==0 && DeleteFileW(path));
}
int main(void)
{
    int i,fill[193];
    DWORD rc;
    HANDLE thread;
    unsigned char *base=(unsigned char *)GetModuleHandleW(L"ucrtbase.dll");
    CHECK(ll_compatible(base,&local_data) && !ll_compatible(base,&other_data));
    printf("DIFFERENT_DLL from=0x%lx local=0x%lx stride=%lu\n",other_data.rva,local_data.rva,local_data.stride);
    SetEnvironmentVariableW(L"RUBY_TEST_LOWIO",NULL);
    for(i=0;i<193;++i) {
        fill[i]=_open("NUL",_O_RDONLY|_O_NOINHERIT|_O_BINARY);
        CHECK(fill[i]>=0);
    }
    printf("PREFILL last_fd=%d\n",fill[192]);
    bench(0,0); bench(1,0);
    thread=(HANDLE)_beginthreadex(NULL,0,churn,NULL,0,NULL);
    CHECK(thread);
    while (!cycles) { CHECK(WaitForSingleObject(thread,1)==WAIT_TIMEOUT); }
    bench(0,1); bench(1,1);
    InterlockedExchange(&stop_work,1);
    CHECK(WaitForSingleObject(thread,5000)==WAIT_OBJECT_0 && GetExitCodeThread(thread,&rc) && !rc);
    CloseHandle(thread);
    for(i=0;i<193;++i) CHECK(!_close(fill[i]));
    positions();
    puts("HOST PASS");
    return 0;
}
