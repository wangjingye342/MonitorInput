// g++ -O2 -static tests/clipconflict.cpp -o clipconflict-test.exe
// All clipboard and owner-process calls below are simulated.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

namespace fake {
constexpr WCHAR server[]=L"C:\\App\\Tencent\\WeType\\4.0\\wetype_server.exe";
static const WCHAR *path=server;
static DWORD sequence=71;
static UINT format=CF_HDROP;
static int formats=1,reads,processes,race;
static bool denied,busy,opened,locked;
static HWND window=reinterpret_cast<HWND>(17);
static const HANDLE process=reinterpret_cast<HANDLE>(42);
alignas(DROPFILES) static BYTE data[1024];
static size_t dataLength;

static BOOL open(HWND w) {
    assert(!w && !opened);
    if(busy)return FALSE;
    if(race==1)sequence++;
    opened=true;
    return TRUE;
}
static BOOL close() {
    assert(opened && !locked);
    opened=false;
    if(race==4)sequence++;
    return TRUE;
}
static DWORD thread(HWND w,DWORD *pid) { assert(opened && w==window);*pid=11;return 12; }
static HANDLE lookup(DWORD access,BOOL inherit,DWORD pid) {
    assert(opened && access==PROCESS_QUERY_LIMITED_INFORMATION && !inherit && pid==11);
    if(denied)return nullptr;
    processes++;
    return process;
}
static BOOL query(HANDLE h,DWORD flags,WCHAR *out,DWORD *n) {
    assert(opened && h==process && !flags);
    if(!path || wcslen(path)>=*n)return FALSE;
    wcscpy(out,path);
    *n=DWORD(wcslen(path));
    if(race==2)sequence++;
    return TRUE;
}
static BOOL release(HANDLE h) { assert(h==process);processes--;return TRUE; }
static HANDLE get(UINT f) {
    assert(opened && f==CF_HDROP && f==format && formats==1);
    if(race==3)sequence++;
    if(race==5)formats++;
    reads++;
    return data;
}
static void *lock(HANDLE h) { assert(opened && !locked && h==data);locked=true;return h; }
static BOOL unlock(HANDLE h) { assert(locked && h==data);locked=false;return FALSE; }

template<class C,size_t N> static void item(const C (&text)[N]) {
    DROPFILES h={};
    h.pFiles=sizeof h;h.fWide=sizeof(C)==sizeof(WCHAR);
    dataLength=sizeof h+sizeof text;
    assert(dataLength<=sizeof data);
    memcpy(data,&h,sizeof h);
    memcpy(data+sizeof h,text,sizeof text);
}
}

#define OpenClipboard fake::open
#define CloseClipboard fake::close
#define CountClipboardFormats() fake::formats
#define EnumClipboardFormats(x) fake::format
#define GetClipboardSequenceNumber() fake::sequence
#define GetClipboardOwner() fake::window
#define GetWindowThreadProcessId fake::thread
#define OpenProcess fake::lookup
#define QueryFullProcessImageNameW fake::query
#define CloseHandle fake::release
#define GetClipboardData fake::get
#define GlobalSize(x) fake::dataLength
#define GlobalLock fake::lock
#define GlobalUnlock fake::unlock
#include "../windows/clipconflict.h"

int main() {
    using namespace fake;
    item(L"C:\\Temp\\test.PnG\0");
    auto candidate=[] {return ImageClip_WeTypeReplacement(70,71);};
    assert(candidate() && ImageClip_WeTypeReplacement(68,71));
    path=L"D:\\a\\tEnCeNt\\wEtYpE\\v1\\sub\\WETYPE_SERVER.EXE";
    item("D:\\cache\\frame.JpEg\0");assert(candidate());
    sequence=1;assert(ImageClip_WeTypeReplacement(UINT32_MAX,1));sequence=71;
    int before=reads;
    assert(!ImageClip_WeTypeReplacement(0,71) && !ImageClip_WeTypeReplacement(67,71));
    assert(!ImageClip_WeTypeReplacement(71,71) && !ImageClip_WeTypeReplacement(72,71));
    assert(!ImageClip_WeTypeReplacement(70,72) && !ImageClip_WeTypeReplacement(0x100000046ULL,71));
    busy=true;assert(!candidate());busy=false;
    denied=true;assert(!candidate());denied=false;
    path=nullptr;assert(!candidate());
    path=L"C:\\Unrelated\\wetype_server.exe";assert(!candidate());
    path=L"C:\\xTencent\\WeType\\4\\wetype_server.exe";assert(!candidate());
    path=L"C:\\Tencent\\WeType\\4\\wetype_server.exe.bak";assert(!candidate());
    path=L"C:\\Tencent\\WeType\\..\\wetype_server.exe";assert(!candidate());
    path=server;
    format=CF_UNICODETEXT;assert(!candidate());
    format=CF_PRIVATEFIRST;assert(!candidate());
    format=CF_HDROP;formats=2;assert(!candidate());formats=1;
    race=1;assert(!candidate());sequence=71;
    race=2;assert(!candidate());sequence=71;
    assert(before==reads);
    race=3;assert(!candidate());sequence=71;
    race=4;assert(!candidate());sequence=71;
    race=5;assert(!candidate());formats=1;race=0;
    item(L"C:\\a.png\0C:\\b.jpg\0");assert(!candidate());
    item(L"C:\\x.png.exe\0");assert(!candidate());
    item(L"C:\\x.txt:foo.png\0");assert(!candidate());
    item(L"\\\\other\\cache\\x.png\0");assert(!candidate());
    item(L"C:\\x.png");assert(!candidate());
    item("C:\\x.txt\0");assert(!candidate());
    item("C:\\x.png\0");dataLength=sizeof(DROPFILES)-1;assert(!candidate());
    item(L"C:\\x.png\0");DWORD bad=UINT32_MAX;
    memcpy(data,&bad,sizeof bad);assert(!candidate());
    assert(!opened && !locked && !processes);
    puts("Clipboard replacement filtering and sequence races passed.");
}
