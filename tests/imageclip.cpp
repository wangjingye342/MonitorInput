// g++ -O2 -static tests/imageclip.cpp -o imageclip-test.exe -lwindowscodecs -lole32 -luuid
// Exercise the real Windows codecs with synthetic pixels and a fake clipboard.
#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include "../shared/clipboard.h"
#define MI_CLIP_CONFLICT_MOCK
static bool ImageClip_WeTypeReplacement(uint64_t,uint64_t){ return false; }
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

namespace fake {
static std::map<std::wstring,UINT> registered;
static std::map<UINT,HGLOBAL> content;
static bool listening,opened,raceRead,raceOpen,denyAtCommit;
static int gets,empties,permissions;
static DWORD sequence=10;
static UINT firstPublished;
static int busy;
static MIClipReplacement checkReplacement;
static const HWND hwnd=reinterpret_cast<HWND>(42);
static UINT reg(const WCHAR *s) {
    auto found=registered.find(s);
    if(found!=registered.end())return found->second;
    UINT id=0xc000+UINT(registered.size());
    return registered[s]=id;
}
static BOOL listen(HWND w) { assert(!listening && w==hwnd);return listening=true; }
static BOOL unlisten(HWND w) { assert(listening && w==hwnd);listening=false;return TRUE; }
static BOOL open(HWND w) {
    assert(listening && w==hwnd && !opened);
    if(busy){busy--;return FALSE;}
    if(raceOpen)sequence++;
    opened=true;
    return TRUE;
}
static BOOL close() { assert(opened);opened=false;return TRUE; }
static void reset() {
    for(auto it:content)assert(!GlobalFree(it.second));
    content.clear();sequence++;
}
static BOOL empty() { assert(opened);reset();empties++;return TRUE; }
static HANDLE get(UINT f) {
    assert(opened && f!=CF_TEXT && f!=CF_UNICODETEXT && f!=CF_HDROP);
    if(raceRead)sequence++;
    gets++;
    return content.at(f);
}
static HANDLE set(UINT f,HANDLE h) {
    assert(opened && h && !content.count(f));
    if(content.empty())firstPublished=f;
    sequence++;
    return content[f]=h;
}
static UINT next(UINT f) {
    assert(opened);
    auto it=content.upper_bound(f);
    return it==content.end()?0:it->first;
}
static void put(UINT f,const void *bytes,size_t n) {
    HGLOBAL mem=GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT,n);
    assert(mem && !opened && !content.count(f));
    memcpy(GlobalLock(mem),bytes,n);
    GlobalUnlock(mem);content[f]=mem;sequence++;
}
}
extern "C" void mi_clip_watch_replacement(MIClipReplacement check) { fake::checkReplacement=check; }
extern "C" void mi_clip_committed(uint64_t seq) { assert(!fake::opened && seq==fake::sequence); }
extern "C" int mi_clip_can_write(void) {
    fake::permissions++;
    return !(fake::opened && fake::denyAtCommit);
}
#define AddClipboardFormatListener fake::listen
#define RemoveClipboardFormatListener fake::unlisten
#define RegisterClipboardFormatW fake::reg
#define GetClipboardOwner() fake::hwnd
#define OpenClipboard fake::open
#define CloseClipboard fake::close
#define EmptyClipboard fake::empty
#define GetClipboardData fake::get
#define SetClipboardData fake::set
#define EnumClipboardFormats fake::next
#define GetClipboardSequenceNumber() fake::sequence
#define IsClipboardFormatAvailable(f) fake::content.count(f)
#include "../windows/imageclip.cpp"

static const BYTE pixels[]={
    8,31,200,255, 5,120,12,128, 17,230,91,0,
    9,16,78,255,  1,122,66,255, 23,233,9,255
};
static Bytes readPNG(bool ok,size_t limit=1024,size_t *length=nullptr) {
    size_t size=123;
    Bytes p(ImageClip_Read(fake::sequence,limit,&size));
    assert(!fake::opened && bool(p)==ok);
    if(length)*length=size;
    if(ok)assert(size>32 && size<=limit);
    return p;
}
static void check(const BYTE *p,size_t n,const BYTE *want) {
    Codec codec;assert(codec.ready());
    Image image;
    bool tooLarge=false;
    assert(decodePNG(p,n,image,tooLarge) && !tooLarge && image.w==3 && image.h==2);
    assert(!memcmp(image.pixels.get(),want,sizeof pixels));
}
int main() {
    using namespace fake;
    assert(ImageClip_Init(hwnd) && ImageClip_Init(hwnd) && listening);
    BITMAPINFOHEADER h={};
    h.biSize=sizeof h;h.biWidth=3;h.biHeight=-2;h.biPlanes=1;h.biBitCount=32;
    BYTE dib[sizeof h+sizeof pixels]={};
    memcpy(dib,&h,sizeof h);memcpy(dib+sizeof h,pixels,sizeof pixels);
    put(CF_DIB,dib,sizeof dib);
    size_t n=0;
    Bytes png=readPNG(true,1024,&n);
    check(png.get(),n,pixels);
    size_t over=0;
    readPNG(false,8,&over);assert(over==9);
    raceRead=true;readPNG(false);raceRead=false;
    assert(!ImageClip_Write(sequence-1,png.get(),n));
    assert(!ImageClip_Write(sequence,png.get(),n-2));
    png.get()[n-1]^=1;
    assert(!ImageClip_Write(sequence,png.get(),n));
    png.get()[n-1]^=1;
    denyAtCommit=true;assert(!ImageClip_Write(sequence,png.get(),n));denyAtCommit=false;
    raceOpen=true;assert(!ImageClip_Write(sequence,png.get(),n));raceOpen=false;
    assert(!empties && !opened);
    busy=9;
    assert(ImageClip_Write(sequence,png.get(),n));
    assert(!busy && firstPublished==reg(L"PNG") && checkReplacement);
    assert(empties==1 && !opened && content.count(reg(L"PNG")) && content.count(CF_DIB) &&
           content.count(CF_DIBV5) && content.count(formats[marker]) && content.count(formats[cloud]));
    int before=fake::gets;readPNG(false);assert(fake::gets==before);

    // Test each representation independently, including odd-width DIB padding.
    for(UINT f:{UINT(CF_DIBV5),UINT(CF_DIB),reg(L"PNG")}) {
        auto saved=content;
        content.clear();content[f]=saved[f];
        size_t len;
        Bytes again=readPNG(true,1024,&len);
        BYTE expected[sizeof pixels];memcpy(expected,pixels,sizeof pixels);
        if(f==CF_DIB) {
            for(size_t i=0;i<sizeof expected;i+=4) {
                for(int c=0;c<3;c++)
                    expected[i+c]=BYTE(255-((255-pixels[i+c])*pixels[i+3]+127)/255);
                expected[i+3]=255;
            }
        }
        check(again.get(),len,expected);
        content=saved;
    }
    reset();
    DWORD zero=0,one=1;
    put(CF_UNICODETEXT,&zero,4);readPNG(false);
    for(UINT f:{UINT(CF_PRIVATEFIRST),UINT(CF_HDROP),reg(L"FileGroupDescriptorW"),
                reg(L"ExcludeClipboardContentFromMonitorProcessing"),
                reg(L"CanIncludeInClipboardHistory"),reg(L"CanUploadToCloudClipboard")}) {
        reset();put(CF_DIB,dib,sizeof dib);put(f,&zero,4);readPNG(false);
    }
    reset();put(reg(L"image/png"),png.get(),n);
    put(reg(L"CanIncludeInClipboardHistory"),&one,4);readPNG(true);
    // BI_RGB with zero padding in every fourth byte is opaque BGRX.
    reset();
    BYTE opaque[sizeof pixels];memcpy(opaque,pixels,sizeof pixels);
    for(size_t i=3;i<sizeof pixels;i+=4) {
        dib[sizeof h+i]=0;
        opaque[i]=255;
    }
    put(CF_DIB,dib,sizeof dib);
    size_t paddedSize;
    Bytes padded=readPNG(true,1024,&paddedSize);
    check(padded.get(),paddedSize,opaque);
    assert(ImageClip_Write(sequence,padded.get(),paddedSize) && firstPublished==CF_DIB);
    reset();
    h.biHeight=INT_MIN;memcpy(dib,&h,sizeof h);put(CF_DIB,dib,sizeof dib);
    readPNG(false,1024,&over);assert(over==1025);
    reset();h.biHeight=2;h.biClrUsed=UINT_MAX;memcpy(dib,&h,sizeof h);
    put(CF_DIB,dib,sizeof dib);readPNG(false);
    reset();png.get()[16]=0x7f;put(reg(L"PNG"),png.get(),n);
    readPNG(false,1024,&over);assert(over==1025);
    assert(!ImageClip_Write(sequence,png.get(),n) && empties==2);
    reset();ImageClip_Close();assert(!listening && !opened && !checkReplacement);
    puts("Synthetic PNG/DIB alpha, clipboard privacy, commit races and limits passed.");
}
