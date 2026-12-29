/* Test only, in an isolated process. Identify our own UCRT's lowio
 * table without depending on changes to its block pointer array. */
#define main unused_allocation_test
#include "lowio-layout.c"
#undef main
#define MAX_OWN 4
#define MAX_CAND 768
#define BOUNDS (LL_ROWS*LL_NBLOCKS)
struct ll_probe {
    int n;
    int fd[MAX_OWN];
    intptr_t handle[MAX_OWN];
};
struct ll_candidate {
    DWORD rva;
    uintptr_t ptr[MAX_OWN];
    SIZE_T size[MAX_OWN];
};
struct ll_trial {
    int count,checked,seen,found,passes;
    struct ll_layout layout;
};
static struct ll_candidate candidates[MAX_CAND];
static int shape(const uintptr_t *t,int last)
{
    int j,ended=0;
    for (j=0;j<LL_NBLOCKS;++j) {
        if (!t[j]) {
            if (j<=last) return 0;
            ended=1;
        }
        else if (ended || (t[j] % sizeof(void *)) || t[j]<65536) return 0;
    }
    return 1;
}
/* Read writable image data once; dense prefix of block pointers, then
 * zero or more NULLs. Full tables and holes in the fd set are fine. */
static int shortlist(const struct ll_probe *p)
{
    int n=0, high=0, i;
    unsigned r;
    for(i=0;i<p->n;++i)
        if(p->fd[i]/LL_ROWS>high) high=p->fd[i]/LL_ROWS;
    snapshots(0);
    for (r=0;r<nranges;++r) {
        struct data_set *s=&ranges[r];
        size_t j;
        for (j=0;j+LL_NBLOCKS<=s->words;++j) {
            const uintptr_t *t=&s->s[0][j];
            struct ll_candidate *c;
            if (!shape(t,high)) continue;
            CHECK(n<MAX_CAND);
            c=&candidates[n++];
            c->rva=s->start+(DWORD)(j*sizeof(void *));
            for(i=0;i<p->n;++i) {
                c->ptr[i]=t[p->fd[i]/LL_ROWS];
                c->size[i]=0;
            }
        }
        free(s->s[0]);
        s->s[0]=NULL;
    }
    return n;
}
/* Optional stronger filter. During HeapLock only compare addresses and
 * record the reported allocation size. Never open fds or allocate here. */
static int intersect(int n,int used)
{
    PROCESS_HEAP_ENTRY e;
    int i,j;
    DWORD err;
    HANDLE heap=GetProcessHeap();
    memset(&e,0,sizeof e);
    if(!HeapLock(heap)) return 0;
    while(HeapWalk(heap,&e)) {
        if (!(e.wFlags&PROCESS_HEAP_ENTRY_BUSY) ||
            e.cbData<LL_ROWS*sizeof(struct ll_prefix)) continue;
        for(i=0;i<n;++i) for(j=0;j<used;++j) {
            if(candidates[i].ptr[j]==(uintptr_t)e.lpData)
                candidates[i].size[j]=e.cbData;
        }
    }
    err=GetLastError();
    if(!HeapUnlock(heap)) return 0;
    return err==ERROR_NO_MORE_ITEMS;
}
static int rows(const struct ll_probe *p, const struct ll_candidate *c, DWORD stride, int changed)
{
    int i;
    for(i=0;i<p->n;++i) {
        uintptr_t offset=stride*(p->fd[i]%LL_ROWS), b=c->ptr[i], actual;
        unsigned char row[sizeof(struct ll_prefix)];
        intptr_t h;
        if (b>UINTPTR_MAX-offset ||
            !ll_copy((uintptr_t)crt+c->rva+sizeof(void *)*(p->fd[i]/LL_ROWS),&actual,sizeof(actual),MEM_IMAGE,crt) ||
            actual!=b || !ll_copy(b+offset,row,sizeof row,MEM_PRIVATE,NULL)) return 0;
        memcpy(&h,row+offsetof(struct ll_prefix,osfhnd),sizeof h);
        if(h!=p->handle[i] || row[offsetof(struct ll_prefix,osfile)]!=(i==changed?0xd1:0x51)) return 0;
    }
    return 1;
}
static int reacts(const struct ll_probe *p, const struct ll_candidate *c, DWORD stride)
{
    int i;
    if (!rows(p,c,stride,-1)) return 0;
    for(i=0;i<p->n;++i) {
        int match;
        CHECK(_setmode(p->fd[i],_O_TEXT)==_O_BINARY);
        match=rows(p,c,stride,i);
        CHECK(_setmode(p->fd[i],_O_BINARY)==_O_TEXT);
        if(!match || !rows(p,c,stride,-1)) return 0;
    }
    return 1;
}
/* Examine the first probe with the smallest nonzero row index. A single
 * bounded copy covers every possible stride at low fds. For high rows
 * fall back to individual reads instead of extending beyond a block. */
static unsigned stride_mask(const struct ll_probe *p, const struct ll_candidate *c)
{
    unsigned char buf[(LL_ROWS-1)*64+sizeof(intptr_t)];
    int i,which=-1;
    unsigned row=LL_ROWS,mask=0,delta;
    size_t offset,len;
    uintptr_t base;
    for(i=0;i<p->n;++i) {
        unsigned r=p->fd[i]%LL_ROWS;
        if(r && r<row) { which=i; row=r; }
    }
    if (which<0) return 0;
    offset=sizeof(struct ll_prefix)*row+offsetof(struct ll_prefix,osfhnd);
    len=64*row+sizeof(intptr_t);
    if(offset+len>LL_ROWS*sizeof(struct ll_prefix)) return ~0u;
    base=c->ptr[which];
    if(base>UINTPTR_MAX-offset) return 0;
    if(!ll_copy(base+offset,buf,len,MEM_PRIVATE,NULL)) return ~0u;
    for(delta=0;delta<=64;delta+=sizeof(void *)) {
        intptr_t h;
        memcpy(&h,buf+delta*row,sizeof(h));
        if(h==p->handle[which]) mask|=1u<<(delta/sizeof(void *));
    }
    return mask;
}

static int trial(int use_heap,struct ll_trial *t,int alias)
{
    int i,j,informative=0;
    DWORD stride;
    struct ll_probe p;
    struct ll_layout result={0};
    memset(t,0,sizeof(*t));
    for(p.n=0;p.n<MAX_OWN;++p.n) {
        int fd=_open("NUL",_O_RDONLY|_O_BINARY|_O_NOINHERIT);
        if(fd<0) break;
        CHECK(fd>=3 && fd<BOUNDS);
        p.fd[p.n]=fd;
        p.handle[p.n]=_get_osfhandle(fd);
        CHECK(p.handle[p.n]!=-1);
        if(fd%LL_ROWS!=0) informative=1;
    }
    t->count=p.n;
    if(p.n<2 || !informative) goto out;
    t->seen=shortlist(&p);
    if(use_heap && !intersect(t->seen,p.n)) goto out;
    for(i=0;i<t->seen;++i) {
        struct ll_candidate *c=&candidates[i];
        unsigned mask;
        if(use_heap) {
            for(j=0;j<p.n && c->size[j];++j) {}
            if(j!=p.n) continue;
        }
        ++t->checked;
        mask=stride_mask(&p,c);
        for(stride=sizeof(struct ll_prefix);stride<=sizeof(struct ll_prefix)+64;stride+=sizeof(void *)) {
            if(use_heap) {
                for(j=0;j<p.n && c->size[j]>=LL_ROWS*stride;++j) {}
                if(j!=p.n) continue;
            }
            if(!(mask & (1u<<((stride-sizeof(struct ll_prefix))/sizeof(void *))))) continue;
            ++t->passes;
            if(!reacts(&p,c,stride)) continue;
            result.rva=c->rva;
            result.stride=stride;
            ++t->found;
            /* Inject a second, equally good candidate for the rejection test. */
            if(alias) ++t->found;
        }
    }
out:
    for(i=0;i<p.n;++i) CHECK(!_close(p.fd[i]));
    if(t->found==1) t->layout=result;
    return t->found==1;
}
static LONGLONG measure(int heap,int reps,const char *label,int expected,struct ll_layout *known)
{
    LARGE_INTEGER a,b,freq;
    LONGLONG times[31];
    struct ll_trial t;
    int i,j,ok=0;
    CHECK(reps<=31);
    QueryPerformanceFrequency(&freq);
    for(i=0;i<reps;++i) {
        LONGLONG v;
        QueryPerformanceCounter(&a);
        ok=trial(heap,&t,0);
        QueryPerformanceCounter(&b);
        if(ok && known->rva) CHECK(known->rva==t.layout.rva && known->stride==t.layout.stride);
        if(!expected) CHECK(!ok && !t.layout.rva);
        if(expected && !heap) CHECK(ok);
        if(ok && !known->rva) *known=t.layout;
        v=b.QuadPart-a.QuadPart;
        for(j=i;j>0 && times[j-1]>v;--j) times[j]=times[j-1];
        times[j]=v;
    }
    printf("LOOKUP %-13s heap=%d n=%d candidates=%d checked=%d passes=%d matches=%d rva=0x%lx stride=%lu reps=%d median_us=%.2f\n",
           label,heap,t.count,t.seen,t.checked,t.passes,t.found,t.layout.rva,t.layout.stride,reps,
           1e6*times[reps/2]/freq.QuadPart);
    return times[reps/2];
}
static unsigned char flags(const struct ll_layout *layout,int fd)
{
    uintptr_t addr=ll_address(crt,layout,fd);
    unsigned char val=0;
    CHECK(addr && ll_copy(addr+offsetof(struct ll_prefix,osfile),&val,1,MEM_PRIVATE,NULL));
    return val;
}
static void check_flags(const struct ll_layout *l,int verbose)
{
    HANDLE a,b;
    int plain,append,rd[2];
    unsigned n0,na,np,nt,ne;
    char buf[8];
    a=CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    b=CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    CHECK(a!=INVALID_HANDLE_VALUE && b!=INVALID_HANDLE_VALUE);
    plain=_open_osfhandle((intptr_t)a,0);
    append=_open_osfhandle((intptr_t)b,_O_APPEND);
    CHECK(plain>=0 && append>=0);
    n0=flags(l,plain); na=flags(l,append);
    CHECK(!_close(plain) && !_close(append));
    CHECK(!_pipe(rd,512,_O_BINARY|_O_NOINHERIT));
    np=flags(l,rd[0]);
    CHECK(_setmode(rd[0],_O_TEXT)==_O_BINARY);
    nt=flags(l,rd[0]);
    CHECK(_write(rd[1],"\x1a",1)==1 && !_close(rd[1]));
    CHECK(_read(rd[0],buf,sizeof buf)==0);
    ne=flags(l,rd[0]);
    CHECK(!_close(rd[0]));
    if(verbose) printf("FLAGS nul=%02x append=%02x pipe=%02x text=%02x ctrlz=%02x\n",n0,na,np,nt,ne);
    CHECK(n0==0x41 && na==0x61 && np==0x19 && nt==0x99 && ne==0x9b);
}
static int occupied[BOUNDS];
static void fill(void)
{
    int fd;
    for(;;) {
        fd=_open("NUL",_O_RDONLY|_O_NOINHERIT|_O_BINARY);
        if(fd<0) break;
        CHECK(fd>=3 && fd<BOUNDS && !occupied[fd]);
        occupied[fd]=1;
        if(fd==BOUNDS-1) break;
    }
    CHECK(occupied[BOUNDS-1]);
}
static void drop(int i)
{
    CHECK(occupied[i] && !_close(i));
    occupied[i]=0;
}
static void reset_all(void)
{
    int i;
    for(i=3;i<BOUNDS;++i) if(occupied[i]) drop(i);
}
/* Stress only our own test executable; the worker never uses test fds. */
#include <process.h>
static volatile LONG quitting,loops;
static unsigned __stdcall churn(void *arg)
{
    int n=0;
    HANDLE heap=GetProcessHeap();
    (void)arg;
    while (!InterlockedCompareExchange(&quitting,0,0)) {
        void *v=HeapAlloc(heap,0,64*(sizeof(struct ll_prefix)+sizeof(void *)));
        int fd=_open("NUL",_O_BINARY|_O_RDONLY|_O_NOINHERIT);
        if(!v || fd<0 || _close(fd) || !HeapFree(heap,0,v)) return 1;
        if(++n==16) { n=0; InterlockedIncrement(&loops); }
    }
    return 0;
}
static void stress(struct ll_layout *l)
{
    DWORD rc;
    HANDLE thread=(HANDLE)_beginthreadex(NULL,0,churn,NULL,0,NULL);
    CHECK(thread);
    while (!loops) CHECK(WaitForSingleObject(thread,1)==WAIT_TIMEOUT);
    measure(0,31,"concurrent",1,l);
    measure(1,31,"concurrent",1,l);
    InterlockedExchange(&quitting,1);
    CHECK(WaitForSingleObject(thread,5000)==WAIT_OBJECT_0 && GetExitCodeThread(thread,&rc) && !rc);
    CloseHandle(thread);
    printf("CHURN complete_groups_of_16=%ld\n",loops);
}

static void *load_blocks[30000];
/* Exactly one discovery per process. Setup, test output, symbols and
 * observation of the invalid parameter handler are outside both intervals. */
static int first(int preallocated)
{
    LARGE_INTEGER a,b,c,f;
    struct ll_trial t;
    if(preallocated) {
        fill();
        reset_all();
    }
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    crt=(unsigned char *)GetModuleHandleW(L"ucrtbase.dll");
    CHECK(crt);
    pe=(IMAGE_NT_HEADERS *)ll_headers(crt);
    CHECK(trial(0,&t,0));
    QueryPerformanceCounter(&b);
    check_flags(&t.layout,0);
    QueryPerformanceCounter(&c);
    printf("FIRST pre=%d rva=0x%lx stride=%lu discover_us=%.2f with_flags_us=%.2f\n",
           preallocated,t.layout.rva,t.layout.stride,
           1e6*(b.QuadPart-a.QuadPart)/f.QuadPart,
           1e6*(c.QuadPart-a.QuadPart)/f.QuadPart);
    return 0;
}

int main(int argc,char **argv)
{
    int i,fd,other;
    struct ll_layout l={0};
    struct ll_trial bad;
    HANDLE h=GetProcessHeap();
    if(argc==3 && !strcmp(argv[1],"--first")) return first(atoi(argv[2]));
    crt=(unsigned char *)GetModuleHandleW(L"ucrtbase.dll");
    CHECK(crt);
    pe=(IMAGE_NT_HEADERS *)ll_headers(crt);
    /* No dependency on CodeView, symbols or a build-time table. */
    measure(0,31,"fresh",1,&l);
    measure(1,31,"fresh",1,&l);
    CHECK(!trial(0,&bad,1) && !bad.layout.rva && bad.found==2);
    print_pdb_key();
    if(argc>1) {
        struct match m;
        m.rva=l.rva;m.stride=l.stride;
        CHECK(verify(m,argv[1])==0);
        return 0;
    }
    check_flags(&l,1);
    fd=_open("NUL",_O_RDONLY|_O_NOINHERIT|_O_BINARY);
    other=_open("NUL",_O_RDONLY|_O_NOINHERIT|_O_BINARY);
    CHECK(fd>=3 && other>=3);
    inspect_lock(&l,fd,other);
    CHECK(!_close(fd) && !_close(other));
    fill();
    reset_all();
    measure(0,31,"all_allocated",1,&l);
    measure(1,31,"all_allocated",1,&l);
    stress(&l);
    for(i=0;i<30000;++i) { load_blocks[i]=HeapAlloc(h,0,48+i%127); CHECK(load_blocks[i]); }
    measure(0,7,"loaded",1,&l);
    measure(1,7,"loaded",1,&l);
    for(i=0;i<30000;++i) CHECK(HeapFree(h,0,load_blocks[i]));
    fill();
    measure(0,1,"no_spare",0,&l);
    drop(63); drop(64); drop(513); drop(8191);
    measure(0,7,"scattered",1,&l);
    measure(1,7,"scattered",1,&l);
    fill();
    drop(8190);drop(8191);
    measure(0,7,"last_two",1,&l);
    measure(1,7,"last_two",1,&l);
    fill();
    drop(64); drop(128);
    measure(0,1,"row_zero",0,&l);
    reset_all();
    puts("DIRECT PASS");
    return 0;
}
