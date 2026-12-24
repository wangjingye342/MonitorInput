// Run only on a disposable GitHub-hosted test machine with synthetic data.
// The local Windows test suite uses the in-memory clipboard in imageclip.cpp.
#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include "../shared/clipboard.h"
static uint64_t published=0;
extern "C" void mi_clip_watch_replacement(MIClipReplacement) {}
extern "C" int mi_clip_can_write() { return 1; }
extern "C" void mi_clip_committed(uint64_t seq) { published=seq; }
#include "../windows/imageclip.cpp"

int main() {
#if !defined(MI_EPHEMERAL_CI)
    return 77;
#else
    const char *ci=getenv("GITHUB_ACTIONS"),*runner=getenv("RUNNER_ENVIRONMENT");
    if(!ci || strcmp(ci,"true") || !runner || strcmp(runner,"github-hosted"))return 77;
#endif
    HWND w=CreateWindowExW(0,L"STATIC",L"Clipboard test",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    assert(w && ImageClip_Init(w));
    assert(OpenClipboard(w) && EmptyClipboard() && CloseClipboard());
    Codec codec;
    assert(codec.ready());
    for(BYTE alpha:{BYTE(255),BYTE(168)}) {
        Image source;
        source.w=3;source.h=2;
        source.pixels.reset(static_cast<BYTE *>(malloc(source.size())));
        memset(source.pixels.get(),76,source.size());
        for(UINT i=3;i<source.size();i+=4)source.pixels.get()[i]=alpha;
        size_t n=0;
        Bytes png=encodePNG(source,1024,n);
        assert(png && n>50);
        uint64_t previous=ImageClip_Sequence();
        assert(previous && ImageClip_Write(previous,png.get(),n));
        uint64_t visible=ImageClip_Sequence();
        printf("alpha=%u before=%llu published=%llu visible=%llu\n",alpha,previous,published,visible);
        assert(GetClipboardOwner()==w && IsClipboardFormatAvailable(CF_DIB) &&
               IsClipboardFormatAvailable(formats[pngFormat]) && IsClipboardFormatAvailable(formats[marker]));
        size_t ignored=0;
        assert(!ImageClip_Read(visible,1024,&ignored));
        assert(OpenClipboard(w));
        UINT first=EnumClipboardFormats(0);
        printf("First format %u (DIB=%u, PNG=%u).\n",first,CF_DIB,formats[pngFormat]);
        assert(first==(alpha==255 ? CF_DIB : formats[pngFormat]));
        assert(GetClipboardData(CF_DIB) && GetClipboardData(formats[pngFormat]));
        assert(CloseClipboard());
    }
    ImageClip_Close();
    DestroyWindow(w);
    puts("Native PNG and DIB paste formats verified on isolated desktop.");
    return 0;
}
