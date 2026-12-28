/* Standalone UCRT compatibility experiment. Run in a fresh single-threaded
 * test executable. No private writes and no dependency on symbol files for
 * discovery. Only inspect our own CRT's writable data and our own test fds.
 * This is not an initializer for an embedded or concurrent Ruby. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>

#define COUNT 64
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed: %s at %d\n", #x, __LINE__); exit(1); } } while (0)
struct prefix {
    CRITICAL_SECTION lock;
    intptr_t osfhnd;
    __int64 startpos;
    unsigned char osfile;
};
struct match { uintptr_t rva; size_t stride; };
static unsigned char *crt;
static IMAGE_NT_HEADERS *pe;
static int fds[128];
static intptr_t handles[128];

static int own_data(uintptr_t p, size_t n, DWORD type)
{
    MEMORY_BASIC_INFORMATION mb;
    if (!p || !n || p+n<p || !VirtualQuery((void *)p, &mb, sizeof mb)) return 0;
    return mb.State == MEM_COMMIT && mb.Type == type &&
           (mb.Protect == PAGE_READWRITE || mb.Protect == PAGE_WRITECOPY) &&
           p+n <= (uintptr_t)mb.BaseAddress+mb.RegionSize;
}
static int row(struct match m, int index, unsigned char *flag)
{
    int fd=fds[index];
    uintptr_t block=0, addr;
    intptr_t osfhnd=0;
    size_t offset=m.stride*(fd%COUNT);
    uintptr_t entry=(uintptr_t)crt+m.rva+sizeof(block)*(fd/COUNT);
    if (!own_data(entry,sizeof block,MEM_IMAGE)) return 0;
    memcpy(&block, (void *)entry, sizeof block);
    if (block%sizeof(void*) || block+offset<block ||
        !own_data(block,offset+sizeof(struct prefix),MEM_PRIVATE)) return 0;
    addr=block+offset;
    memcpy(&osfhnd,(void *)(addr+offsetof(struct prefix,osfhnd)),sizeof osfhnd);
    if (osfhnd!=handles[index]) return 0;
    memcpy(flag,(void *)(addr+offsetof(struct prefix,osfile)),1);
    return 1;
}
static int fits(struct match m, int n)
{
    unsigned char f;
    int i;
    for(i=0;i<n;i++)
        if (!row(m,i,&f) || !(f&1) || (f&0x80)) return 0;
    return 1;
}
static int discover(struct match *found)
{
    int n=0;
    unsigned i;
    IMAGE_SECTION_HEADER *s=IMAGE_FIRST_SECTION(pe);
    for(i=0;i<pe->FileHeader.NumberOfSections;i++,s++) {
        size_t j,delta;
        DWORD attr=s->Characteristics;
        if (!(attr&IMAGE_SCN_MEM_WRITE) || (attr&IMAGE_SCN_MEM_EXECUTE)) continue;
        for (j=0;j+sizeof(uintptr_t)<=s->Misc.VirtualSize;j+=sizeof(uintptr_t)) {
            uintptr_t slot=s->VirtualAddress+j;
            if (slot<sizeof(void*)*(fds[0]/COUNT)) continue;
            for(delta=0;delta<=64;delta+=sizeof(void*)) {
                struct match m;
                m.rva=slot-sizeof(void*)*(fds[0]/COUNT);
                m.stride=sizeof(struct prefix)+delta;
                if (fits(m,4)) { *found=m; n++; }
            }
        }
    }
    return n;
}
static void new_fd(int i)
{
    fds[i] = i ? _dup(fds[0]) : _open("NUL",_O_RDONLY|_O_BINARY|_O_NOINHERIT);
    CHECK(fds[i]>=0);
    handles[i]=_get_osfhandle(fds[i]);
    CHECK(handles[i]!=-1);
}
static void check_modes(struct match m, int i, int neighbor)
{
    unsigned char before,changed,after,other,other2;
    CHECK(row(m,i,&before) && row(m,neighbor,&other));
    CHECK(_setmode(fds[i],_O_TEXT)==_O_BINARY);
    CHECK(row(m,i,&changed) && row(m,neighbor,&other2));
    CHECK(_setmode(fds[i],_O_BINARY)==_O_TEXT);
    CHECK(row(m,i,&after));
    CHECK((before^changed)==0x80 && before==after && other==other2);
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
int main(int argc,char **argv)
{
    int i,n,extra;
    struct match m={0,0};
    crt=(unsigned char *)GetModuleHandleW(L"ucrtbase.dll");
    CHECK(crt);
    pe=(IMAGE_NT_HEADERS *)(crt+((IMAGE_DOS_HEADER *)crt)->e_lfanew);
    printf("bits=%u export=%d\n",(unsigned)sizeof(void*)*8,
      !!GetProcAddress((HMODULE)crt,"__pioinfo"));
    print_pdb_key();
    for(i=0;i<4;i++)new_fd(i);
    n=discover(&m);
    printf("DISCOVERY candidates=%d first_fd=%d rva=0x%lx stride=%u\n",n,fds[0],(unsigned long)m.rva,(unsigned)m.stride);
    CHECK(n==1);
    check_modes(m,0,1);
    /* Hold out the next block and all newly opened descriptors. */
    for(i=4;i<69;i++)new_fd(i);
    CHECK(fds[0]/COUNT!=fds[68]/COUNT);
    CHECK(fits(m,69));
    check_modes(m,68,67);
    extra=fds[2];
    CHECK(!_close(extra));
    new_fd(2);
    CHECK(fds[2]==extra && fits(m,69));
    printf("VALIDATED handles=69 last_fd=%d mode_toggle=both_blocks neighbor=unchanged reuse=ok\n",fds[68]);
    for(i=0;i<69;i++) CHECK(!_close(fds[i]));
    if(argc>1)return verify(m,argv[1]);
    return 0;
}
