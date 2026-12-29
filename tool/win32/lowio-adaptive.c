/* Independent test of growing later fd blocks after startup. No helper,
 * single-threaded only. Compare with a known answer AFTER discovery. */
#define main reference_test_main
#include "lowio-layout.c"
#undef main
#include "lowio-layout-data.h"
#define LIMIT 320
static int owned[LIMIT+4];
static void shift_samples(void)
{
    unsigned i;
    for(i=0;i<nranges;++i) {
        free(ranges[i].s[0]);
        ranges[i].s[0]=ranges[i].s[1];
        ranges[i].s[1]=ranges[i].s[2];
        ranges[i].s[2]=NULL;
    }
}
static int own(void)
{
    int fd=_open("NUL",_O_BINARY|_O_RDONLY|_O_NOINHERIT);
    CHECK(fd>=0);
    return fd;
}
int main(int argc,char **argv)
{
    struct ll_layout layout={0};
    LARGE_INTEGER freq,a,b;
    int count=0,slots=0,n=0,j,i,boundary=0,first,highest,have=0;
    int pre=argc>1?atoi(argv[1]):0;
    int used[600],used_n=0;
    crt=(unsigned char *)GetModuleHandleW(L"ucrtbase.dll");
    CHECK(crt && ll_identity(crt,&layout));
    pe=(IMAGE_NT_HEADERS *)ll_headers(crt);
    CHECK(pre>=0 && pre<=512);
    if(pre) {
        while(used_n<600) {
            used[used_n]=own();
            if(used[used_n++]>=pre) break;
        }
        if(argc<3) while(used_n) CHECK(!_close(used[--used_n]));
    }
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&a);
    snapshots(0);
    while(count<LIMIT) {
        int fd=owned[count++]=own();
        if(fd<64 || fd%64) continue;
        snapshots(++slots);
        if(slots!=2) continue;
        boundary=fd/64-1;
        n=locate(boundary,&layout.rva);
        if(n!=0) break;
        shift_samples();
        slots=1;
    }
    first=owned[0]; highest=owned[count-1];
    if(n==1) {
        CHECK(count>=2);
        for(j=(int)sizeof(struct ll_prefix);j<=(int)sizeof(struct ll_prefix)+64;j+=(int)sizeof(void *)) {
            struct ll_layout v=layout;
            v.stride=j;
            if(!ll_compatible(crt,&v)) continue;
            for(i=0;i<count && ll_matches(crt,&v,owned[i],0);++i) {}
            if(i==count) { ++have; layout.stride=j; }
        }
        CHECK(have==1);
        CHECK(ll_toggle(crt,&layout,highest,highest-1));
        inspect_lock(&layout,highest,highest-1);
        inspect_lock(&layout,first,owned[1]);
        CHECK(layout.rva==ll_known.rva && layout.stride==ll_known.stride);
    }
    else CHECK(n==0 && !layout.rva && !have);
    for(i=count;i>0;--i) CHECK(!_close(owned[i-1]));
    QueryPerformanceCounter(&b);
    printf("INLINE pre=%d retained=%d first=%d last=%d opened=%d block_pair=%d,%d match=%d elapsed_us=%.1f\n",
           pre,used_n,first,highest,count,boundary,boundary+1,have,1e6*(b.QuadPart-a.QuadPart)/freq.QuadPart);
    CHECK(have==(pre<256 || used_n>0));
    while(used_n) CHECK(!_close(used[--used_n]));
    for(i=0;i<(int)nranges;++i) for(j=0;j<3;++j) free(ranges[i].s[j]);
    return 0;
}
