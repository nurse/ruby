/* Discover a UCRT layout in this isolated executable only. No inherited
 * CRT descriptors are closed. Only _open and _close on private NUL fds. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <dbghelp.h>
#include "lowio-layout-common.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed: %s at %d, errno=%d\n", #x, __LINE__, errno); exit(1); } } while (0)
static unsigned char *crt;
static IMAGE_NT_HEADERS *pe;
struct match { uintptr_t rva; size_t stride; };
struct data_set { DWORD start; size_t words; uintptr_t *s[3]; };
static struct data_set ranges[16];
static unsigned nranges;

/* Three observations of writable image data. No private bytes at this point. */
static void snapshots(int step)
{
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(pe);
    unsigned i, n = 0;
    for (i=0; i<pe->FileHeader.NumberOfSections; ++i,++sec) {
        DWORD flags = sec->Characteristics;
        size_t size = sec->Misc.VirtualSize;
        struct data_set *d;
        if (!(flags & IMAGE_SCN_MEM_WRITE) || (flags & IMAGE_SCN_MEM_EXECUTE) ||
            size < LL_NBLOCKS*sizeof(void *)) continue;
        CHECK(n < sizeof(ranges)/sizeof(ranges[0]));
        d = &ranges[n++];
        d->words = size/sizeof(void *);
        d->start = sec->VirtualAddress;
        d->s[step] = (uintptr_t *)malloc(size);
        CHECK(d->s[step]);
        {
            SIZE_T got=0;
            CHECK(ReadProcessMemory(GetCurrentProcess(),crt+d->start,d->s[step],size,&got) && got==size);
        }
    }
    nranges = n;
    CHECK(n);
}
static int transitions(const struct data_set *d, int block, DWORD *rva)
{
    const uintptr_t *a=d->s[0], *b=d->s[1], *c=d->s[2];
    int n=0;
    size_t j;
    for (j=(size_t)block; j+LL_NBLOCKS-block<=d->words; ++j) {
        if (a[j] || !b[j] || b[j]!=c[j] || a[j+1] || b[j+1] || !c[j+1] ||
            b[j]==c[j+1] || (b[j]|c[j+1])%sizeof(void *)) continue;
        if (!a[j-1] || a[j-1]!=b[j-1] || a[j-1]!=c[j-1]) continue;
        ++n;
        *rva = d->start + (DWORD)((j-block)*sizeof(void *));
    }
    return n;
}
static int locate(int block, DWORD *result)
{
    int n=0;
    DWORD rva=0;
    unsigned i;
    for (i=0; i<nranges; ++i) n+=transitions(&ranges[i],block,&rva);
    if(n==1) *result=rva;
    return n;
}
/* Zero candidates and two candidates must both fail without publishing an RVA. */
static void negatives(void)
{
    uintptr_t buf[3][2*LL_NBLOCKS] = {{0}};
    struct data_set saved = ranges[0];
    unsigned old = nranges;
    DWORD rva = 0x4321;
    int i;
    nranges=1;
    ranges[0].start = 0x2000;
    ranges[0].words = 2*LL_NBLOCKS;
    for(i=0;i<3;++i) ranges[0].s[i]=buf[i];
    CHECK(locate(1,&rva)==0 && rva==0x4321);
    for(i=0;i<2;++i) {
        int k=i*LL_NBLOCKS;
        buf[0][k]=buf[1][k]=buf[2][k]=16;
        buf[1][k+1]=buf[2][k+1]=32;
        buf[2][k+2]=48;
    }
    CHECK(locate(1,&rva)==2 && rva==0x4321);
    ranges[0]=saved;
    nranges=old;
}

typedef void (__cdecl *ll_handler)(const wchar_t *,const wchar_t *,const wchar_t *,unsigned,uintptr_t);
typedef ll_handler (__cdecl *ll_setter)(ll_handler);
struct owner_state { LONG depth; HANDLE owner; };
static uintptr_t focus, adjacent;
static struct owner_state during, neighbor;
static int samples;
static int observe(uintptr_t loc, struct owner_state *s)
{
    return ll_copy(loc+offsetof(CRITICAL_SECTION,RecursionCount),&s->depth,sizeof(s->depth),MEM_PRIVATE,NULL) &&
           ll_copy(loc+offsetof(CRITICAL_SECTION,OwningThread),&s->owner,sizeof(s->owner),MEM_PRIVATE,NULL);
}
static void __cdecl capture(const wchar_t *expr, const wchar_t *func, const wchar_t *file,
                            unsigned line, uintptr_t reserved)
{
    (void)expr; (void)func; (void)file; (void)line; (void)reserved;
    if (observe(focus,&during) && observe(adjacent,&neighbor)) ++samples;
}
static int held_by_reader(const struct owner_state *s)
{
    return s->depth==1 && (uintptr_t)s->owner==GetCurrentThreadId();
}
/* Diagnostic only: in the release UCRT an odd UTF-16 read length is
 * checked while lowio holds the fd lock. Do not touch the lock directly. */
static void inspect_lock(const struct ll_layout *layout,int fd,int other)
{
    struct owner_state pre,post;
    ll_setter set=(ll_setter)(void *)GetProcAddress((HMODULE)crt,"_set_thread_local_invalid_parameter_handler");
    ll_handler old, active;
    int rc, err;
    wchar_t buf[2]={0};
    CHECK(set);
    focus=ll_address(crt,layout,fd);
    adjacent=ll_address(crt,layout,other);
    CHECK(focus && adjacent);
    CHECK(_setmode(fd,_O_U16TEXT)==_O_BINARY);
    CHECK(observe(focus,&pre) && !pre.depth && !pre.owner);
    samples=0;
    old=set(capture);
    errno=0;
    rc=_read(fd,buf,1);
    err=errno;
    active=set(old);
    CHECK(active==capture);
    CHECK(observe(focus,&post) && !post.depth && !post.owner);
    CHECK(_setmode(fd,_O_BINARY)!=-1);
    printf("LOCK fd=%d rc=%d errno=%d callbacks=%d depth=%ld/%ld/%ld self=%d adjacent_idle=%d\n",
           fd,rc,err,samples,pre.depth,during.depth,post.depth,held_by_reader(&during),!neighbor.depth && !neighbor.owner);
    CHECK(rc==-1 && err==EINVAL && samples==1 && held_by_reader(&during));
    CHECK(!neighbor.depth && !neighbor.owner && !held_by_reader(&neighbor));
}
static int testfd[220], nfds;
static int next_fd(void)
{
    int fd=_open("NUL",_O_RDONLY|_O_BINARY|_O_NOINHERIT);
    CHECK(fd>=0 && nfds<220);
    testfd[nfds++]=fd;
    return fd;
}
static void emit(const struct ll_layout *v)
{
    FILE *f=fopen("lowio-layout-data.h","wb");
    unsigned j;
    CHECK(f);
    fprintf(f,"/* Generated for one UCRT image. */\nstatic const struct ll_layout ll_known = {0x%lx, %lu, 0x%lx, {",v->rva,v->stride,v->image_size);
    for(j=0;j<sizeof v->rsds;++j) fprintf(f,"%s0x%02x",j?",":"",v->rsds[j]);
    CHECK(fputs("}};\n",f)!=EOF && !fclose(f));
}

static void print_pdb_key(void)
{
    IMAGE_DATA_DIRECTORY d=pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    IMAGE_DEBUG_DIRECTORY *rec=(IMAGE_DEBUG_DIRECTORY *)(crt+d.VirtualAddress);
    unsigned i,j;
    for(i=0;i<d.Size/sizeof *rec;i++) {
        const unsigned char *p=crt+rec[i].AddressOfRawData;
        GUID g; DWORD age;
        if(rec[i].Type!=IMAGE_DEBUG_TYPE_CODEVIEW || rec[i].SizeOfData<25 || memcmp(p,"RSDS",4))continue;
        memcpy(&g,p+4,sizeof g); memcpy(&age,p+20,4);
        printf("PDB=%s KEY=%08lX%04X%04X",p+24,g.Data1,g.Data2,g.Data3);
        for(j=0;j<8;j++) printf("%02X",g.Data4[j]);
        printf("%lX\n",age);
    }
}
/* Independently cross-check against the matching PDB only after discovery. */
static int verify(struct match m,const char *dir)
{
    HANDLE self=GetCurrentProcess();
    char path[MAX_PATH],buf[sizeof(SYMBOL_INFO)+MAX_SYM_NAME];
    const char *names[]={"ucrtbase!__pioinfo","ucrtbase!___pioinfo","ucrtbase!_pioinfo"};
    unsigned i;
    SYMBOL_INFO *sym=(SYMBOL_INFO *)buf;
    CHECK(GetModuleFileNameA((HMODULE)crt,path,MAX_PATH));
    SymSetOptions(SYMOPT_EXACT_SYMBOLS|SYMOPT_FAIL_CRITICAL_ERRORS|SYMOPT_NO_PROMPTS);
    CHECK(SymInitialize(self,dir,FALSE));
    CHECK(SymLoadModuleEx(self,NULL,path,"ucrtbase",(DWORD64)(uintptr_t)crt,0,NULL,0));
    memset(buf,0,sizeof buf);
    sym->SizeOfStruct=sizeof *sym; sym->MaxNameLen=MAX_SYM_NAME;
    for(i=0;i<sizeof(names)/sizeof(names[0]);i++) {
        if(SymFromName(self,names[i],sym)){
            DWORD64 actual=sym->Address-(DWORD64)(uintptr_t)crt;
            printf("PDB_CHECK name=%s rva=0x%lx match=%d\n",names[i],(unsigned long)actual,actual==m.rva);
            CHECK(actual==m.rva);
            SymCleanup(self); return 0;
        }
    }
    fprintf(stderr,"PDB symbol unavailable (%lu)\n",GetLastError());
    SymCleanup(self);return 2;
}
int main(int argc, char **argv)
{
    struct ll_layout info={0}, altered;
    int i,j,first,n,match=0;
    LARGE_INTEGER freq,a,b;
    int child=argc==3 && !strcmp(argv[1],"--child");
    int prewarm=argc>1 && !strcmp(argv[1],"--prewarmed");
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&a);
    crt=(unsigned char *)GetModuleHandleW(L"ucrtbase.dll");
    CHECK(crt && ll_identity(crt,&info));
    pe=(IMAGE_NT_HEADERS *)ll_headers(crt);
    if (child) {
        const char *hex="0123456789abcdef";
        CHECK(strlen(argv[2])==2*sizeof info.rsds);
        for (i=0;i<(int)sizeof info.rsds;++i)
            CHECK(argv[2][2*i]==hex[info.rsds[i]>>4] && argv[2][2*i+1]==hex[info.rsds[i]&15]);
    }
    if (prewarm) {
        while(next_fd()<128) {}
        while(nfds) CHECK(!_close(testfd[--nfds]));
    }
    negatives();
    first=next_fd();
    CHECK(first>=0 && first<64);
    while (testfd[nfds-1]<63) next_fd();
    snapshots(0);
    CHECK(next_fd()==64);
    snapshots(1);
    while (testfd[nfds-1]<127) next_fd();
    CHECK(next_fd()==128);
    snapshots(2);
    n=locate(1,&info.rva);
    printf("DELTA first=%d transitions=%d published=0x%lx before_private_reads=1 prewarmed=%d\n",first,n,info.rva,prewarm);
    if(prewarm) {
        CHECK(n==0 && !info.rva);
        while(nfds) CHECK(!_close(testfd[--nfds]));
        puts("PREWARMED no_growth=refused");
        return 0;
    }
    CHECK(n==1 && info.rva);
    for(j=(int)sizeof(struct ll_prefix);j<=(int)sizeof(struct ll_prefix)+64;j+=(int)sizeof(void *)) {
        struct ll_layout trial=info;
        trial.stride=j;
        if (!ll_compatible(crt,&trial)) continue;
        for(i=0;i<nfds;++i)
            if(!ll_matches(crt,&trial,testfd[i],0)) break;
        if(i==nfds) { info.stride=j; ++match; }
    }
    CHECK(match==1 && ll_compatible(crt,&info));
    CHECK(ll_toggle(crt,&info,testfd[0],testfd[1]));
    CHECK(ll_toggle(crt,&info,64,65));
    CHECK(ll_toggle(crt,&info,128,127));
    inspect_lock(&info,testfd[0],testfd[1]);
    inspect_lock(&info,64,65);
    inspect_lock(&info,128,127);
    while(testfd[nfds-1]<193) next_fd();
    CHECK(ll_toggle(crt,&info,192,193));
    for(i=0;i<nfds;++i) CHECK(ll_matches(crt,&info,testfd[i],0));
    QueryPerformanceCounter(&b);
    printf("LAYOUT ptr=%u rva=0x%lx stride=%lu fds=%d last=193 elapsed_us=%.1f\n",
           (unsigned)sizeof(void*),info.rva,info.stride,nfds,1000000.0*(b.QuadPart-a.QuadPart)/freq.QuadPart);
    print_pdb_key();
    altered=info; altered.rsds[0]^=1;
    CHECK(!ll_compatible(crt,&altered));
    altered=info; altered.stride+=sizeof(void *);
    CHECK(!ll_matches(crt,&altered,65,0));
    altered=info; altered.rva+=sizeof(void *);
    CHECK(!ll_matches(crt,&altered,65,0));
    puts("NEGATIVE none=refused ambiguous=refused image=refused stride=refused rva=refused");
    while(nfds) CHECK(!_close(testfd[--nfds]));
    if(child) {
        CHECK(info.stride<=120 && !(info.stride%8) && info.rva<0x400000 && !(info.rva%4));
        return (int)(0x5a000000 | ((info.stride/8)<<20) | (info.rva/4));
    }
    if(argc>1) {
        struct match m={0,0};
        m.rva=info.rva; m.stride=info.stride;
        CHECK(verify(m,argv[1])==0);
    }
    emit(&info);
    return 0;
}
