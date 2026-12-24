#pragma once
// Native text and file adapters. Clipboard payloads are untrusted, including
// the local DROPFILES list. No shell parsing, shortcut resolution or launching.
#include <windows.h>
#include <shlobj.h>
#include <stdint.h>
#include <cstring>
#include <cwchar>
#include <cstdlib>
#include <string>
#include <vector>
#include <utility>

namespace clipitems {
using std::wstring;
constexpr size_t textLimit=1024u*1024, maxFiles=32, maxName=240, maxDrop=128u*1024;

inline std::string utf8(const wstring &s) {
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0,nullptr,nullptr);
    std::string out(n,'\0');
    if(n && !WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),&out[0],n,nullptr,nullptr))
        return {};
    return out;
}
inline wstring wide(const BYTE *p,size_t n,UINT cp=CP_UTF8) {
    const char *s=reinterpret_cast<const char *>(p);
    int len=MultiByteToWideChar(cp,MB_ERR_INVALID_CHARS,s,int(n),nullptr,0);
    wstring out(len,0);
    if(len && !MultiByteToWideChar(cp,MB_ERR_INVALID_CHARS,s,int(n),&out[0],len))return {};
    return out;
}

inline BYTE *readText(const BYTE *p,size_t n,size_t limit,size_t &length) {
    const WCHAR *s=reinterpret_cast<const WCHAR *>(p);
    size_t end=0;
    while(end<n/sizeof(WCHAR) && s[end])++end;
    if(!end || end==n/sizeof(WCHAR))return nullptr;
    wstring text;
    text.reserve(end);
    for(size_t i=0;i<end;i++) {
        if(s[i]!=L'\r')text+=s[i];
        else {
            text+=L'\n';
            if(i+1<end && s[i+1]==L'\n')++i;
        }
    }
    auto bytes=utf8(text);
    if(bytes.empty()) { length=SIZE_MAX;return nullptr; }
    if(bytes.size()>limit || bytes.size()>textLimit) { length=limit+1;return nullptr; }
    BYTE *out=static_cast<BYTE *>(malloc(bytes.size()));
    if(out) { length=bytes.size();memcpy(out,bytes.data(),length); }
    return out;
}

inline wstring writeText(const BYTE *p,size_t n) {
    if(!n || n>textLimit || memchr(p,0,n))return {};
    auto text=wide(p,n);
    wstring out;
    out.reserve(text.size());
    for(size_t i=0;i<text.size();i++) {
        if(text[i]==L'\n' || text[i]==L'\r') {
            out+=L"\r\n";
            if(text[i]==L'\r' && i+1<text.size() && text[i+1]==L'\n')++i;
        } else out+=text[i];
    }
    return out;
}

inline bool fileOwner(HWND hwnd) {
    DWORD pid=0;
    if(!hwnd || !GetWindowThreadProcessId(hwnd,&pid) || !pid)return false;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process)return false;
    WCHAR path[1024];
    DWORD n=DWORD(sizeof path/sizeof *path);
    BOOL ok=QueryFullProcessImageNameW(process,0,path,&n);
    CloseHandle(process);
    if(!ok || n>=sizeof path/sizeof *path)return false;
    path[n]=0;
    const WCHAR *name=wcsrchr(path,L'\\');
    if(!name || !*++name)return false;
    // Competing sync services can turn a screenshot into a temporary file.
    // Never read these as user-selected files, even without a descriptor.
    return _wcsnicmp(name,L"wetype",6) && _wcsnicmp(name,L"logiopt",7) &&
           _wcsnicmp(name,L"logi_flow",9) && _wcsnicmp(name,L"logiflow",8) &&
           _wcsnicmp(name,L"logitech",8) && _wcsicmp(name,L"flow.exe");
}

inline bool same(const wstring &a,const wstring &b) {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
inline bool safeComponent(const wstring &s) {
    if(s.empty() || s.size()>255 || s.back()==L'.' || s.back()==L' ' ||
       s.find_first_of(L"\\/:*?\"<>|")!=wstring::npos)return false;
    for(WCHAR c:s)if(c<32 || (c>=127 && c<=159))return false;
    auto base=s.substr(0,s.find(L'.'));
    while(!base.empty() && base.back()==L' ')base.pop_back();
    for(auto device:{L"CON",L"PRN",L"AUX",L"NUL",L"CONIN$",L"CONOUT$",L"CLOCK$"})
        if(same(base,device))return false;
    if(base.size()==4 && (same(base.substr(0,3),L"COM") || same(base.substr(0,3),L"LPT")) &&
       wcschr(L"0123456789\u00b9\u00b2\u00b3",base[3]))return false;
    return true;
}
inline bool filename(const wstring &s) {
    if(!safeComponent(s))return false;
    auto dot=s.rfind(L'.');
    if(dot!=wstring::npos) {
        auto ext=s.substr(dot);
        for(auto link:{L".lnk",L".url",L".webloc",L".inetloc",L".website",L".scf",L".desktop",
                       L".library-ms",L".search-ms",L".alias"})
            if(same(ext,link))return false;
    }
    return true;
}

// A clipboard manager can re-publish a file list under a different owner and
// drop the marker. Do not re-export our cache or another sync service's files.
inline bool syncFolder(const wstring &path) {
    for(size_t start=3,end;(end=path.find(L'\\',start))!=wstring::npos;start=end+1) {
        const auto dir=path.substr(start,end-start);
        if(same(dir,L"flow") || !_wcsnicmp(dir.c_str(),L"wetype",6) ||
           !_wcsnicmp(dir.c_str(),L"logiopt",7) || !_wcsnicmp(dir.c_str(),L"logitech",8) ||
           !_wcsnicmp(path.c_str()+start,L"MonitorInput\\Clipboard\\",23))return true;
    }
    return false;
}

// Check the DOS mapping before any filesystem operation. A substituted drive
// can otherwise hide a UNC share or a junction in a parent component.
inline bool localPath(const wstring &path) {
    if(path.size()<4 || path.size()>=32760 || path[1]!=L':' || path[2]!=L'\\' ||
       !((path[0]>=L'A' && path[0]<=L'Z') || (path[0]>=L'a' && path[0]<=L'z')))return false;
    for(size_t pos=3;;) {
        size_t end=path.find(L'\\',pos);
        if(!safeComponent(path.substr(pos,end-pos)))return false;
        if(end==wstring::npos)break;
        pos=end+1;
    }
    WCHAR device[1024];
    if(!QueryDosDeviceW(path.substr(0,2).c_str(),device,1024))return false;
    constexpr WCHAR prefix[]=L"\\Device\\HarddiskVolume";
    constexpr size_t offset=sizeof prefix/sizeof *prefix-1;
    if(_wcsnicmp(device,prefix,offset) || !device[offset] ||
       device[offset+wcsspn(device+offset,L"0123456789")])return false;
    UINT drive=GetDriveTypeW(path.substr(0,3).c_str());
    return drive==DRIVE_FIXED || drive==DRIVE_REMOVABLE;
}
struct Handle {
    HANDLE h=INVALID_HANDLE_VALUE;
    Handle()=default;
    Handle(const Handle&)=delete;
    Handle(Handle &&other) noexcept :h(other.h) { other.h=INVALID_HANDLE_VALUE; }
    ~Handle() { close(); }
    void close() { if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);h=INVALID_HANDLE_VALUE; }
    explicit operator bool() const { return h!=INVALID_HANDLE_VALUE; }
    bool open(const wstring &path,DWORD access,DWORD share,DWORD mode=OPEN_EXISTING) {
        h=CreateFileW((L"\\\\?\\"+path).c_str(),access,share,nullptr,mode,
            FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_NO_RECALL,nullptr);
        return bool(*this);
    }
    bool inspect(BY_HANDLE_FILE_INFORMATION &info,bool directory=false) const {
        constexpr DWORD reject=FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE|FILE_ATTRIBUTE_OFFLINE|
            0x00040000u|0x00400000u; // RECALL_ON_OPEN, RECALL_ON_DATA_ACCESS
        return GetFileType(h)==FILE_TYPE_DISK && GetFileInformationByHandle(h,&info) &&
               !(info.dwFileAttributes&reject) && !!(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)==directory &&
               (directory || info.nNumberOfLinks==1);
    }
    void discard() {
        FILE_DISPOSITION_INFO remove={TRUE};
        SetFileInformationByHandle(h,FileDispositionInfo,&remove,sizeof remove);
    }
    bool read(void *p,DWORD bytes) const {
        DWORD got=0;
        return !bytes || (ReadFile(h,p,bytes,&got,nullptr) && got==bytes);
    }
    bool write(const void *p,DWORD bytes) const {
        DWORD wrote=0;
        return !bytes || (WriteFile(h,p,bytes,&wrote,nullptr) && wrote==bytes);
    }
};

// Pin each ancestor without FILE_SHARE_DELETE before accessing its child.
// Opening only the final component with OPEN_REPARSE_POINT is insufficient.
struct Parents {
    std::vector<Handle> held;
    bool lock(const wstring &path) {
        held.emplace_back();
        BY_HANDLE_FILE_INFORMATION info;
        return held.back().open(path,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE) &&
               held.back().inspect(info,true);
    }
    bool check(const wstring &path) {
        if(!localPath(path))return false;
        for(size_t pos=3;(pos=path.find(L'\\',pos))!=wstring::npos;pos++)
            if(!lock(path.substr(0,pos)))return false;
        return true;
    }
};

inline bool dropPaths(const BYTE *data,size_t n,std::vector<wstring> &paths) {
    if(n<sizeof(DROPFILES) || n>maxDrop)return false;
    DROPFILES header;
    memcpy(&header,data,sizeof header);
    size_t pos=header.pFiles,step=header.fWide?sizeof(WCHAR):1;
    if(pos<sizeof header || pos>=n || pos%step || n%step)return false;
    for(;;) {
        size_t start=pos;
        while(pos<n && (data[pos] || (step==2 && data[pos+1])))pos+=step;
        if(pos>=n)return false;
        if(start==pos)return !paths.empty();
        if(paths.size()>=maxFiles)return false;
        wstring path=header.fWide?wstring(reinterpret_cast<const WCHAR *>(data+start),(pos-start)/step):
            wide(data+start,pos-start,CP_ACP);
        if(path.empty())return false;
        paths.push_back(std::move(path));
        pos+=step;
    }
}

struct Entry {
    wstring name;
    const BYTE *data=nullptr;
    DWORD bytes=0;
};
inline bool distinct(const std::vector<Entry> &items,const wstring &name) {
    if(!filename(name))return false;
    for(const auto &item:items)if(same(item.name,name))return false;
    return true;
}
inline uint32_t number(const BYTE *p,unsigned n) {
    uint32_t value=0;
    while(n--)value=(value<<8)|*p++;
    return value;
}
inline void putNumber(BYTE *&p,uint32_t value,unsigned n) {
    while(n--)*p++=BYTE(value>>(n*8));
}
inline bool parseFiles(const BYTE *p,size_t n,std::vector<Entry> &items) {
    if(n<4)return false;
    uint32_t count=number(p,4);
    if(!count || count>maxFiles)return false;
    p+=4;n-=4;
    for(uint32_t i=0;i<count;i++) {
        if(n<6)return false;
        uint32_t nameBytes=number(p,2),bytes=number(p+2,4);
        p+=6;n-=6;
        if(!nameBytes || nameBytes>maxName || nameBytes>n || bytes>n-nameBytes)return false;
        auto name=wide(p,nameBytes);
        if(!distinct(items,name))return false;
        items.push_back({std::move(name),p+nameBytes,bytes});
        p+=nameBytes+bytes;n-=nameBytes+bytes;
    }
    return !n;
}
inline BYTE *readFiles(const BYTE *p,size_t n,size_t limit,size_t &length) {
    std::vector<wstring> paths;
    std::vector<Entry> items;
    Handle files[maxFiles];
    std::string encoded[maxFiles];
    length=SIZE_MAX;
    if(!dropPaths(p,n,paths))return nullptr;
    size_t total=4;
    for(size_t i=0;i<paths.size();i++) {
        const auto &path=paths[i];
        auto name=path.substr(path.find_last_of(L'\\')+1);
        if(syncFolder(path)) { length=0;return nullptr; }
        if(!distinct(items,name))return nullptr;
        encoded[i]=utf8(name);
        if(encoded[i].empty() || encoded[i].size()>maxName)return nullptr;
        Parents parents;
        BY_HANDLE_FILE_INFORMATION info;
        if(!parents.check(path) || !files[i].open(path,GENERIC_READ,FILE_SHARE_READ) ||
           !files[i].inspect(info))return nullptr;
        total+=6+encoded[i].size();
        if(info.nFileSizeHigh || total>limit || info.nFileSizeLow>limit-total) {
            length=limit+1;return nullptr;
        }
        total+=info.nFileSizeLow;
        items.push_back({std::move(name),nullptr,info.nFileSizeLow});
    }
    BYTE *out=static_cast<BYTE *>(malloc(total)),*cursor=out;
    if(!out)return nullptr;
    putNumber(cursor,uint32_t(items.size()),4);
    for(size_t i=0;i<items.size();i++) {
        putNumber(cursor,uint32_t(encoded[i].size()),2);
        putNumber(cursor,items[i].bytes,4);
        memcpy(cursor,encoded[i].data(),encoded[i].size());
        cursor+=encoded[i].size();
        if(!files[i].read(cursor,items[i].bytes)) { free(out);return nullptr; }
        cursor+=items[i].bytes;
    }
    length=total;
    return out;
}

inline wstring guidName(const GUID &id) {
    WCHAR text[40];
    return StringFromGUID2(id,text,40) ? wstring(L"MI-")+text : wstring();
}

inline bool cacheRoot(Parents &guard,wstring &path,bool create=true) {
    PWSTR folder=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DONT_VERIFY,nullptr,&folder)))return false;
    struct FreeFolder { PWSTR p;~FreeFolder() { CoTaskMemFree(p); } } release{folder};
    path=folder;
    if(!guard.check(path) || !guard.lock(path))return false;
    for(auto component:{L"\\MonitorInput",L"\\Clipboard"}) {
        path+=component;
        if(create && !CreateDirectoryW(path.c_str(),nullptr) && GetLastError()!=ERROR_ALREADY_EXISTS)return false;
        if(!guard.lock(path))return false;
    }
    return true;
}

inline uint64_t timestamp() {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    return (uint64_t(now.dwHighDateTime)<<32)|now.dwLowDateTime;
}
constexpr uint64_t day=86400ULL*10000000ULL;
// A private stream on the *directory* never accompanies files pasted elsewhere.
// Cleanup targets only the original, unchanged files in our own batch. Unknown
// files, new links, renamed files and unrecognized manifests are never removed.
struct Record {
    WCHAR name[maxName+1];
    DWORD volume,high,low,size;
    FILETIME modified;
};
struct Manifest {
    GUID id;
    uint64_t created;
    DWORD count;
    Record files[maxFiles];
};
constexpr auto manifestStream=L":MonitorInput.Clipboard.v1";
inline void cleanBatch(const wstring &path,const WCHAR *name,uint64_t now) {
    if(wcslen(name)!=41 || wcsncmp(name,L"MI-{",4) || !safeComponent(name))return;
    Handle directory,meta;
    BY_HANDLE_FILE_INFORMATION info;
    if(!directory.open(path,DELETE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE) ||
       !directory.inspect(info,true) ||
       !meta.open(path+manifestStream,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE))return;
    Manifest saved;
    if(!meta.read(&saved,sizeof saved) || !saved.count || saved.count>maxFiles ||
       guidName(saved.id)!=name || !saved.created || saved.created>=now || now-saved.created<day)return;
    meta.close();
    for(DWORD i=0;i<saved.count;i++) {
        const Record &r=saved.files[i];
        if(r.name[maxName] || !filename(r.name))continue;
        Handle file;
        if(file.open(path+L"\\"+r.name,DELETE|FILE_READ_ATTRIBUTES,0) && file.inspect(info) &&
           info.dwVolumeSerialNumber==r.volume && info.nFileIndexHigh==r.high && info.nFileIndexLow==r.low &&
           !info.nFileSizeHigh && info.nFileSizeLow==r.size && !CompareFileTime(&info.ftLastWriteTime,&r.modified))
            file.discard();
    }
    directory.discard(); // succeeds only if empty
}
inline void cleanExpired(const wstring &root,uint64_t now) {
    WIN32_FIND_DATAW data;
    struct Search { HANDLE h;~Search() { if(h!=INVALID_HANDLE_VALUE)FindClose(h); } };
    Search scan{FindFirstFileW((root+L"\\MI-{*}").c_str(),&data)};
    if(scan.h==INVALID_HANDLE_VALUE)return;
    do {
        if((data.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))==FILE_ATTRIBUTE_DIRECTORY)
            cleanBatch(root+L"\\"+data.cFileName,data.cFileName,now);
    } while(FindNextFileW(scan.h,&data));
}

struct Batch {
    Parents guard;
    Handle directory,files[maxFiles];
    bool committed=false;
    ~Batch() {
        if(!committed && directory) {
            for(auto &file:files)if(file) { file.discard();file.close(); }
            directory.discard();
        }
    }
    bool prepare(const BYTE *p,size_t n,std::vector<BYTE> &drop) {
        std::vector<Entry> items;
        if(!parseFiles(p,n,items))return false;
        wstring root;
        if(!cacheRoot(guard,root))return false;
        Manifest index={};
        index.created=timestamp();
        if(FAILED(CoCreateGuid(&index.id)))return false;
        auto name=guidName(index.id);
        if(name.empty())return false;
        wstring path=root+L"\\"+name;
        if(!CreateDirectoryW(path.c_str(),nullptr))return false;
        BY_HANDLE_FILE_INFORMATION info;
        if(!directory.open(path,DELETE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE) ||
           !directory.inspect(info,true)) {
            directory.close();
            RemoveDirectoryW(path.c_str());
            return false;
        }
        index.count=DWORD(items.size());
        wstring list;
        for(size_t i=0;i<items.size();i++) {
            const Entry &item=items[i];
            auto target=path+L"\\"+item.name;
            auto &file=files[i];
            if(!file.open(target,GENERIC_WRITE|DELETE|FILE_READ_ATTRIBUTES,0,CREATE_NEW) ||
               !file.inspect(info))return false;
            Handle zone;
            constexpr char motw[]="[ZoneTransfer]\r\nZoneId=3\r\n";
            if(!zone.open(target+L":Zone.Identifier",GENERIC_WRITE,FILE_SHARE_DELETE,CREATE_NEW) ||
               !zone.write(motw,sizeof motw-1))return false;
            zone.close();
            if(!file.write(item.data,item.bytes))return false;
            // Explicitly set the timestamp so the value in the manifest stays
            // stable after closing the file's last writer.
            FILETIME modified;
            GetSystemTimeAsFileTime(&modified);
            if(!SetFileTime(file.h,nullptr,nullptr,&modified) || !file.inspect(info))return false;
            auto &r=index.files[i];
            memcpy(r.name,item.name.data(),item.name.size()*sizeof(WCHAR));
            r.volume=info.dwVolumeSerialNumber;
            r.high=info.nFileIndexHigh;r.low=info.nFileIndexLow;
            r.modified=info.ftLastWriteTime;r.size=item.bytes;
            if(target.size()>=MAX_PATH)list+=L"\\\\?\\";
            list+=target;list+=L'\0';
        }
        Handle metadata;
        if(!metadata.open(path+manifestStream,GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,CREATE_NEW) ||
           !metadata.write(&index,sizeof index))return false;
        DROPFILES header={};
        header.pFiles=sizeof header;header.fWide=TRUE;
        size_t bytes=(list.size()+1)*sizeof(WCHAR);
        drop.resize(sizeof header+bytes);
        memcpy(drop.data(),&header,sizeof header);
        memcpy(drop.data()+sizeof header,list.c_str(),bytes);
        return true;
    }
    void commit() {
        committed=true;
        for(auto &file:files)file.close();
    }
};
}
