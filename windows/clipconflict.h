#pragma once
#include <windows.h>
#include <shlobj.h>
#include <stdint.h>
#include <cstring>
#include <cwchar>

namespace clipconflict {

inline bool weTypeOwner(HWND window) {
    DWORD pid=0;
    if(!window || !GetWindowThreadProcessId(window,&pid) || !pid)return false;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process)return false;
    WCHAR name[1024];
    DWORD length=DWORD(sizeof name/sizeof name[0]);
    BOOL ok=QueryFullProcessImageNameW(process,0,name,&length);
    CloseHandle(process);
    if(!ok || length<3 || length>=sizeof name/sizeof name[0])return false;
    name[length]=0;
    if(name[1]!=L':' || name[2]!=L'\\' || wcsstr(name,L"\\..\\") || wcsstr(name,L"\\.\\"))return false;
    const WCHAR *exe=wcsrchr(name,L'\\');
    if(!exe || _wcsicmp(exe+1,L"wetype_server.exe"))return false;
    constexpr WCHAR folder[]=L"\\Tencent\\WeType\\";
    for(const WCHAR *p=name+2;p<exe;p=wcschr(p+1,L'\\'))
        if(!_wcsnicmp(p,folder,sizeof folder/sizeof folder[0]-1))return true;
    return false;
}

// Examine the bounded DROPFILES multi-string in place. Never resolve a path,
// ask the shell for a thumbnail or touch a file named by the clipboard.
template<typename Char>
inline bool singleImage(const Char *p,size_t count) {
    size_t end=0;
    while(end<count && p[end])end++;
    if(end<6 || end+1>=count || p[end+1])return false;
    if(!((p[0]>='a' && p[0]<='z') || (p[0]>='A' && p[0]<='Z')) ||
       p[1]!=':' || p[2]!='\\')return false;
    size_t base=3,dot=0;
    for(size_t i=base;i<end;i++) {
        if(p[i]=='\\' || p[i]=='/')base=i+1;
        if(p[i]==':')return false;
        if(p[i]=='.')dot=i;
    }
    if(dot<=base)return false;
    const char *const extensions[]={"png","jpg","jpeg","gif","bmp","webp","tif","tiff","heic","heif","avif"};
    for(const char *ext:extensions) {
        size_t i=dot+1;
        while(i<end && *ext) {
            auto c=p[i];
            if(c>='A' && c<='Z')c+=('a'-'A');
            if(c!=*ext)break;
            ++i;++ext;
        }
        if(i==end && !*ext)return true;
    }
    return false;
}

inline bool imageDrop() {
    HANDLE data=GetClipboardData(CF_HDROP);
    if(!data)return false;
    SIZE_T size=GlobalSize(data);
    if(size<sizeof(DROPFILES) || size>128*1024)return false;
    const BYTE *bytes=static_cast<const BYTE *>(GlobalLock(data));
    if(!bytes)return false;
    DROPFILES header;
    memcpy(&header,bytes,sizeof header);
    bool match=false;
    if(header.pFiles>=sizeof header && header.pFiles<size) {
        const BYTE *list=bytes+header.pFiles;
        SIZE_T count=size-header.pFiles;
        if(!header.fWide)match=singleImage(list,count);
        else if(header.pFiles%alignof(WCHAR)==0 && count%sizeof(WCHAR)==0)
            match=singleImage(reinterpret_cast<const WCHAR *>(list),count/sizeof(WCHAR));
    }
    GlobalUnlock(data);
    return match;
}

inline bool onlyDrop() {
    return CountClipboardFormats()==1 && EnumClipboardFormats(0)==CF_HDROP;
}
}

// A hint about a recent competing publication, never permission to overwrite.
// Called with no clipboard lock held. Callers must recheck the sequence at commit.
inline bool ImageClip_WeTypeReplacement(uint64_t previous,uint64_t current) {
    if(!previous || !current || previous>UINT32_MAX || current>UINT32_MAX)return false;
    const DWORD delta=DWORD(current)-DWORD(previous);
    if(!delta || delta>3 || GetClipboardSequenceNumber()!=current || !OpenClipboard(nullptr))return false;
    HWND window=GetClipboardOwner();
    bool match=GetClipboardSequenceNumber()==current && clipconflict::onlyDrop() &&
        clipconflict::weTypeOwner(window) &&
        GetClipboardSequenceNumber()==current && GetClipboardOwner()==window &&
        clipconflict::imageDrop() && GetClipboardSequenceNumber()==current &&
        GetClipboardOwner()==window && clipconflict::onlyDrop();
    return CloseClipboard() && match && GetClipboardSequenceNumber()==current;
}
