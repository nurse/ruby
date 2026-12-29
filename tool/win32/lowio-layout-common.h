/* Experimental compatibility checks for the dynamically linked release UCRT.
 * Read only our own image, then rows for live descriptors we own. */
#ifndef LOWIO_LAYOUT_COMMON_H
#define LOWIO_LAYOUT_COMMON_H
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <io.h>
#include <fcntl.h>
#include <string.h>
#define LL_NBLOCKS 128
#define LL_ROWS 64
struct ll_prefix {
    CRITICAL_SECTION lock;
    intptr_t osfhnd;
    __int64 startpos;
    unsigned char osfile;
};
struct ll_layout {
    DWORD rva, stride, image_size;
    unsigned char rsds[20]; /* CodeView GUID and age, no PDB needed */
};
static int ll_copy(uintptr_t p, void *out, size_t n, DWORD type, const void *base)
{
    SIZE_T got = 0;
    MEMORY_BASIC_INFORMATION m;
    if (!p || p > UINTPTR_MAX-n || !VirtualQuery((void *)p, &m, sizeof m)) return 0;
    if (m.State != MEM_COMMIT || m.Type != type ||
        (m.Protect != PAGE_READWRITE && m.Protect != PAGE_WRITECOPY) ||
        (base && base != m.AllocationBase) ||
        p - (uintptr_t)m.BaseAddress > m.RegionSize ||
        n > m.RegionSize - (p - (uintptr_t)m.BaseAddress)) return 0;
    return ReadProcessMemory(GetCurrentProcess(), (const void *)p, out, n, &got) && got == n;
}
static const IMAGE_NT_HEADERS *ll_headers(const unsigned char *base)
{
    return (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
}
static int ll_identity(const unsigned char *base, struct ll_layout *info)
{
    const IMAGE_NT_HEADERS *nt = ll_headers(base);
    IMAGE_DATA_DIRECTORY d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    const IMAGE_DEBUG_DIRECTORY *r = (const IMAGE_DEBUG_DIRECTORY *)(base + d.VirtualAddress);
    unsigned i;
    info->image_size = nt->OptionalHeader.SizeOfImage;
    for (i=0; i<d.Size/sizeof(*r); ++i) {
        DWORD a = r[i].AddressOfRawData;
        if (r[i].Type == IMAGE_DEBUG_TYPE_CODEVIEW && a && r[i].SizeOfData >= 24 &&
            a <= info->image_size-24 && !memcmp(base+a,"RSDS",4)) {
            memcpy(info->rsds,base+a+4,sizeof(info->rsds));
            return 1;
        }
    }
    return 0;
}
static int ll_compatible(const unsigned char *base, const struct ll_layout *info)
{
    struct ll_layout actual;
    return base && ll_identity(base,&actual) &&
           info->image_size == actual.image_size &&
           !memcmp(info->rsds,actual.rsds,sizeof(info->rsds)) &&
           info->rva && info->rva % sizeof(void *) == 0 &&
           info->rva <= actual.image_size - LL_NBLOCKS*sizeof(void *) &&
           info->stride >= sizeof(struct ll_prefix) &&
           info->stride <= sizeof(struct ll_prefix)+64 &&
           info->stride % sizeof(void *) == 0;
}
static uintptr_t ll_address(const unsigned char *base, const struct ll_layout *info, int fd)
{
    uintptr_t block, delta, entry;
    if ((unsigned)fd >= LL_NBLOCKS*LL_ROWS) return 0;
    entry = (uintptr_t)base + info->rva + sizeof(block)*(fd/LL_ROWS);
    if (!ll_copy(entry,&block,sizeof(block),MEM_IMAGE,base)) return 0;
    delta = info->stride*(fd % LL_ROWS);
    if (!block || block % sizeof(void *) || block > UINTPTR_MAX-delta) return 0;
    return block+delta;
}
static int ll_matches(const unsigned char *base, const struct ll_layout *info,
                      int fd, int text)
{
    unsigned char buf[sizeof(struct ll_prefix)];
    intptr_t value;
    uintptr_t addr = ll_address(base,info,fd);
    if (!ll_copy(addr,buf,sizeof(buf),MEM_PRIVATE,NULL)) return 0;
    memcpy(&value,buf+offsetof(struct ll_prefix,osfhnd),sizeof value);
    return value != -1 && value == _get_osfhandle(fd) &&
           (buf[offsetof(struct ll_prefix,osfile)] & 0xd1) == (text ? 0xd1 : 0x51);
}
/* Only change one of our own descriptors, through _setmode. */
static int ll_toggle(const unsigned char *base, const struct ll_layout *info, int a, int b)
{
    int ok;
    if (!ll_matches(base,info,a,0) || !ll_matches(base,info,b,0)) return 0;
    if (_setmode(a,_O_TEXT) != _O_BINARY) return 0;
    ok = ll_matches(base,info,a,1) && ll_matches(base,info,b,0);
    return _setmode(a,_O_BINARY) == _O_TEXT && ok && ll_matches(base,info,a,0);
}
#endif
