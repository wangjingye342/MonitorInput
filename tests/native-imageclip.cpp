// Run only on a disposable GitHub-hosted test machine with synthetic data.
// The local Windows test suite uses the in-memory clipboard in imageclip.cpp.
#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <cwchar>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include "../shared/clipboard.h"
static uint64_t published=0;
extern "C" void mi_clip_preparing(uint64_t,int) {}
extern "C" void mi_clip_rendered(uint64_t,uint64_t) {}
extern "C" int mi_clip_offer_files(uint64_t,const BYTE *,size_t,void *,MIClipFileRead) { return 0; }
extern "C" void mi_clip_file_sink(MIClipFileBegin,MIClipFileWrite,MIClipFileEnd) {}
extern "C" void mi_clip_watch_replacement(MIClipReplacement) {}
extern "C" int mi_clip_can_write() { return 1; }
extern "C" void mi_clip_committed(uint64_t seq) { published=seq; }
#include "../windows/imageclip.cpp"

static void testTextAndFiles(HWND w) {
    constexpr BYTE text[]={0xe4,0xbd,0xa0,0xe5,0xa5,0xbd,'\n'};
    constexpr WCHAR native[]=L"\u4f60\u597d\r\n";
    Block source;
    assert(source.copy(native,sizeof native) && OpenClipboard(w) && EmptyClipboard() &&
           source.publish(CF_UNICODETEXT) && CloseClipboard());
    int kind=0;
    size_t n=0;
    Bytes read(ImageClip_ReadAny(ImageClip_Sequence(),1024,MI_CLIP_TEXT,&kind,&n));
    assert(read && kind==MI_CLIP_TEXT && n==sizeof text && !memcmp(text,read.get(),n));
    assert(ImageClip_WriteAny(ImageClip_Sequence(),kind,read.get(),n));
    assert(OpenClipboard(w) && IsClipboardFormatAvailable(formats[marker]) && IsClipboardFormatAvailable(formats[cloud]));
    {
        Locked value(CF_UNICODETEXT);
        assert(value.data && GlobalSize(value.handle)>=sizeof native && !memcmp(value.data,native,sizeof native));
    }
    assert(CloseClipboard());
    constexpr BYTE files[]={0,0,0,2,0,10,0,0,0,7,0xe6,0x8a,0xa5,0xe5,0x91,0x8a,'.','t','x','t',
        0xe4,0xbd,0xa0,0xe5,0xa5,0xbd,10,0,9,0,0,0,0,'e','m','p','t','y','.','b','i','n'};
    assert(ImageClip_WriteAny(ImageClip_Sequence(),MI_CLIP_FILES,files,sizeof files));
    assert(OpenClipboard(w) && IsClipboardFormatAvailable(formats[marker]) &&
           IsClipboardFormatAvailable(formats[effect]) && IsClipboardFormatAvailable(formats[cloud]));
    auto drop=static_cast<HDROP>(GetClipboardData(CF_HDROP));
    WCHAR path[MAX_PATH];
    assert(drop && DragQueryFileW(drop,0xffffffff,nullptr,0)==2 &&
           DragQueryFileW(drop,0,path,MAX_PATH)>0 && CloseClipboard());
    const std::wstring file(path);
    assert(file.substr(file.rfind(L'\\')+1)==L"\u62a5\u544a.txt");
    const auto folder=file.substr(0,file.rfind(L'\\'));
    const auto id=folder.substr(folder.rfind(L'\\')+1);
    {
        clipitems::Handle input;
        BYTE contents[sizeof text];
        assert(input.open(file,GENERIC_READ,FILE_SHARE_READ) &&
               input.read(contents,sizeof contents) && !memcmp(text,contents,sizeof text));
    }
    assert(!ImageClip_ReadAny(ImageClip_Sequence(),1024,MI_CLIP_FILES,&kind,&n));
    assert(OpenClipboard(w) && EmptyClipboard() && CloseClipboard());
    clipitems::cleanBatch(folder,id.c_str(),clipitems::timestamp()+clipitems::day);
    assert(GetFileAttributesW(folder.c_str())==INVALID_FILE_ATTRIBUTES);
}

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
    testTextAndFiles(w);
    ImageClip_Close();
    DestroyWindow(w);
    puts("Native PNG, DIB, Unicode text and HDROP verified on isolated desktop.");
    return 0;
}
