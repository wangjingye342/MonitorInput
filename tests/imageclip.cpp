// g++ -O2 -static tests/imageclip.cpp -o imageclip-test.exe -lwindowscodecs -lole32 -luuid -lshell32
// Exercise the real Windows codecs with synthetic pixels and a fake clipboard.
#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <wincodec.h>
#include "../shared/clipboard.h"
#define MI_CLIP_CONFLICT_MOCK
static bool ImageClip_WeTypeReplacement(uint64_t,uint64_t){ return false; }
#include <cstdio>
#include <cstring>
#include <functional>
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
static int gets,empties,permissions,renders;
static MIClipFileBegin beginFiles;
static MIClipFileWrite writeFiles;
static MIClipFileEnd endFiles;
static std::function<int(const BYTE *,size_t,void *,MIClipFileRead)> offer;
static uint64_t diskFree=8ull*1024*1024*1024;
static BOOL space(const WCHAR *,ULARGE_INTEGER *available,ULARGE_INTEGER *,ULARGE_INTEGER *) {
    available->QuadPart=diskFree;return TRUE;
}
static DWORD sequence=10;
static UINT firstPublished;
static UINT failPublish;
static std::wstring sandbox;
static const WCHAR *exe=L"C:\\Windows\\explorer.exe";
static HRESULT local(REFKNOWNFOLDERID folder,DWORD,HANDLE,PWSTR *result) {
    assert(folder==FOLDERID_LocalAppData && !sandbox.empty() && !opened);
    size_t bytes=(sandbox.size()+1)*sizeof(WCHAR);
    *result=static_cast<PWSTR>(CoTaskMemAlloc(bytes));
    assert(*result);
    memcpy(*result,sandbox.c_str(),bytes);
    return S_OK;
}
static BOOL processName(HANDLE,DWORD,WCHAR *path,DWORD *n) {
    if(!exe)return FALSE;
    assert(wcslen(exe)<*n);
    *n=DWORD(wcslen(exe));
    wcscpy(path,exe);
    return TRUE;
}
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
static bool renderOnClose;
static BOOL close() {
    assert(opened);
    opened=false;
    if(renderOnClose) { renderOnClose=false;sequence++; }
    return TRUE;
}
static void reset() {
    for(auto it:content)assert(!GlobalFree(it.second));
    content.clear();sequence++;
}
static BOOL empty() { assert(opened);reset();empties++;return TRUE; }
static HANDLE get(UINT f) {
    assert(opened && f!=CF_TEXT);
    assert(f!=reg(L"FileContents") && f!=reg(L"FileGroupDescriptorW"));
    if(raceRead)sequence++;
    gets++;
    return content.at(f);
}
static HANDLE set(UINT f,HANDLE h) {
    assert(opened && h && !content.count(f));
    if(failPublish==f)return nullptr;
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
extern "C" void mi_clip_preparing(uint64_t seq,int kind) {
    // The asynchronous notification precedes a possibly delayed data request.
    assert(fake::opened && seq==fake::sequence);
    assert(kind==MI_CLIP_IMAGE || kind==MI_CLIP_TEXT || kind==MI_CLIP_FILES);
}
extern "C" void mi_clip_rendered(uint64_t expected,uint64_t current) {
    assert(current!=expected && current==fake::sequence);
    fake::renders++;
}
extern "C" int mi_clip_offer_files(uint64_t seq,const BYTE *data,size_t n,void *context,MIClipFileRead read) {
    assert(!fake::opened && seq==fake::sequence);
    return fake::offer ? fake::offer(data,n,context,read) : 0;
}
extern "C" void mi_clip_file_sink(MIClipFileBegin begin,MIClipFileWrite write,MIClipFileEnd end) {
    fake::beginFiles=begin;fake::writeFiles=write;fake::endFiles=end;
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
#define SHGetKnownFolderPath fake::local
#define GetDiskFreeSpaceExW fake::space
#define GetWindowThreadProcessId(hwnd,pid) ((hwnd)?(*(pid)=42):0)
#define OpenProcess(flags,inherit,id) CreateEventW(nullptr,0,0,nullptr)
#define QueryFullProcessImageNameW fake::processName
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

static void testCompressedPixels(const BYTE *png,size_t n) {
    using namespace fake;
    assert(chunkCRC(reinterpret_cast<const BYTE *>("123456789"),9)==0xcbf43926u);
    // Split an IDAT chunk in two. A round trip preserving that exact split
    // proves the compressed pixels weren't recomputed by the PNG encoder.
    std::vector<BYTE> clean(png,png+33);
    auto word=[&](UINT value) {
        for(int shift=24;shift>=0;shift-=8)clean.push_back(BYTE(value>>shift));
    };
    auto chunk=[&](const BYTE *bytes,UINT count) {
        word(count);
        size_t start=clean.size();
        clean.insert(clean.end(),{'I','D','A','T'});
        clean.insert(clean.end(),bytes,bytes+count);
        word(chunkCRC(clean.data()+start,count+4));
    };
    bool split=false;
    for(size_t pos=33;pos+12<=n;) {
        UINT len=big32(png+pos);
        assert(len<=n-pos-12);
        const BYTE *type=png+pos+4;
        if(!memcmp(type,"IDAT",4)) {
            if(!split && len>1) {
                chunk(type+4,len/2);chunk(type+4+len/2,len-len/2);
                split=true;
            } else chunk(type+4,len);
        } else if(!memcmp(type,"IEND",4))clean.insert(clean.end(),png+pos,png+pos+12);
        pos+=12+len;
    }
    assert(split);
    std::vector<BYTE> withText={0,0,0,8,'t','E','X','t','k',0,'s','e','c','r','e','t'};
    UINT crc=chunkCRC(withText.data()+4,12);
    for(int shift=24;shift>=0;shift-=8)withText.push_back(BYTE(crc>>shift));
    withText.insert(withText.begin(),clean.begin(),clean.begin()+33);
    withText.insert(withText.end(),clean.begin()+33,clean.end());
    withText.insert(withText.end(),8,0xae); // bytes outside IEND
    put(reg(L"PNG"),withText.data(),withText.size());
    size_t len;
    auto sent=readPNG(true,clean.size(),&len);
    assert(len==clean.size() && !memcmp(sent.get(),clean.data(),len));
    check(sent.get(),len,pixels);
    assert(ImageClip_Write(sequence,withText.data(),withText.size()));
    auto published=content.at(reg(L"PNG"));
    assert(GlobalSize(published)>=len && !memcmp(GlobalLock(published),clean.data(),len));
    GlobalUnlock(published);
    reset();
    withText[43]^=1; // a corrupt ancillary chunk must also be rejected
    put(reg(L"PNG"),withText.data(),withText.size());
    readPNG(false);
    assert(!ImageClip_Write(sequence,withText.data(),withText.size()));
    reset();
}

static constexpr int all=MI_CLIP_IMAGE|MI_CLIP_TEXT|MI_CLIP_FILES;
static Bytes readAny(int expectedKind,size_t expectedSize,int mask=all,size_t limit=2*1024*1024) {
    int kind=-1;
    size_t n=55;
    Bytes bytes(ImageClip_ReadAny(fake::sequence,limit,mask,&kind,&n));
    assert(!fake::opened && bool(bytes)==(expectedKind!=0));
    assert((!bytes || kind==expectedKind) && expectedSize==n);
    return bytes;
}

static void testText() {
    using namespace fake;
    constexpr WCHAR original[]=L"\u4f60\u597d\r\nA\rB\n\U0001F600";
    constexpr char utf[]="\xe4\xbd\xa0\xe5\xa5\xbd\nA\nB\n\xf0\x9f\x98\x80";
    constexpr size_t size=sizeof utf-1;
    constexpr WCHAR normalized[]=L"\u4f60\u597d\r\nA\r\nB\r\n\U0001F600";
    put(CF_UNICODETEXT,original,sizeof original);
    int before=fake::gets;
    readAny(0,0,MI_CLIP_FILES|MI_CLIP_IMAGE);
    assert(fake::gets==before);
    auto bytes=readAny(MI_CLIP_TEXT,size);
    assert(!memcmp(bytes.get(),utf,size));
    readAny(0,size,all,size-1);
    raceRead=true;readAny(0,0);raceRead=false;
    assert(!ImageClip_WriteAny(sequence-1,MI_CLIP_TEXT,bytes.get(),size));
    denyAtCommit=true;assert(!ImageClip_WriteAny(sequence,MI_CLIP_TEXT,bytes.get(),size));denyAtCommit=false;
    assert(ImageClip_WriteAny(sequence,MI_CLIP_TEXT,bytes.get(),size));
    assert(firstPublished==CF_UNICODETEXT && content.count(formats[marker]) && content.count(formats[cloud]));
    assert(!memcmp(GlobalLock(content.at(CF_UNICODETEXT)),normalized,sizeof normalized));
    GlobalUnlock(content.at(CF_UNICODETEXT));
    before=fake::gets;
    readAny(0,0);assert(fake::gets==before);
    reset();
    const BYTE invalid[]={0xc0,0x80,0};
    assert(!ImageClip_WriteAny(sequence,MI_CLIP_TEXT,invalid,2));
    assert(!ImageClip_WriteAny(sequence,MI_CLIP_TEXT,invalid+1,2));
    WCHAR broken[]={0xd800,0};
    put(CF_UNICODETEXT,broken,sizeof broken);
    readAny(0,SIZE_MAX);
    reset();
    std::wstring huge(1024*1024+1,L'A');
    put(CF_UNICODETEXT,huge.c_str(),(huge.size()+1)*sizeof(WCHAR));
    readAny(0,2*1024*1024+1);
    assert(!ImageClip_WriteAny(sequence,MI_CLIP_TEXT,reinterpret_cast<const BYTE *>(huge.c_str()),huge.size()));
    for(UINT f:{UINT(CF_DIB),UINT(CF_BITMAP),UINT(CF_HDROP),UINT(CF_PRIVATEFIRST),reg(L"PNG"),
                reg(L"FileNameW"),reg(L"FileContents"),reg(L"Clipboard Viewer Ignore"),
                reg(L"CanIncludeInClipboardHistory"),reg(L"CanUploadToCloudClipboard")}) {
        reset();
        DWORD zero=0;
        put(f,&zero,4);put(CF_UNICODETEXT,original,sizeof original);
        readAny(0,0,MI_CLIP_TEXT);
    }
    reset();
    failPublish=formats[marker];
    assert(!ImageClip_WriteAny(sequence,MI_CLIP_TEXT,bytes.get(),size) && content.empty());
    failPublish=0;
}

static void putDrop(const std::vector<std::wstring> &paths) {
    DROPFILES header={};header.pFiles=sizeof header;header.fWide=TRUE;
    std::wstring list;
    for(auto &s:paths){ list+=s;list+=L'\0'; }
    std::vector<BYTE> raw(sizeof header+(list.size()+1)*sizeof(WCHAR));
    memcpy(raw.data(),&header,sizeof header);
    memcpy(raw.data()+sizeof header,list.c_str(),raw.size()-sizeof header);
    fake::put(CF_HDROP,raw.data(),raw.size());
}
static void synthetic(const std::wstring &path,const char *data) {
    clipitems::Handle f;
    assert(f.open(path,GENERIC_WRITE,0,CREATE_NEW) && f.write(data,DWORD(strlen(data))));
}
static bool exists(const std::wstring &s) { return GetFileAttributesW(s.c_str())!=INVALID_FILE_ATTRIBUTES; }
static void testFiles() {
    using namespace fake;
    using namespace clipitems;
    GUID id;
    WCHAR cwd[MAX_PATH];
    assert(GetCurrentDirectoryW(MAX_PATH,cwd)<MAX_PATH && SUCCEEDED(CoCreateGuid(&id)));
    sandbox=std::wstring(cwd)+L"\\mock-"+guidName(id);
    assert(CreateDirectoryW(sandbox.c_str(),nullptr));
    const std::wstring a=sandbox+L"\\\u62a5\u544a.txt",b=sandbox+L"\\empty.bin";
    // Cross-platform fixture: two files, a Unicode name and an empty file.
    const BYTE payload[]={0,0,0,2,0,10,0,0,0,7,0xe6,0x8a,0xa5,0xe5,0x91,0x8a,'.','t','x','t',
        0xe4,0xbd,0xa0,0xe5,0xa5,0xbd,10,0,9,0,0,0,0,'e','m','p','t','y','.','b','i','n'};
    synthetic(a,"\xe4\xbd\xa0\xe5\xa5\xbd\n");synthetic(b,"");
    putDrop({a,b});
    DWORD one=1,move=2,copyOrLink=5;
    put(CF_DIB,&one,4);put(CF_UNICODETEXT,&one,4);
    for(auto shellName:{L"Shell IDList Array",L"Shell Object Offsets",L"FileName",L"FileNameW",
                        L"DataObject",L"FileAttributesArray",L"Ole Private Data"})
        put(reg(shellName),&one,4);
    int before=fake::gets;
    readAny(0,0,MI_CLIP_IMAGE|MI_CLIP_TEXT);
    const WCHAR *good=exe;
    for(auto ownerName:{L"C:\\Tencent\\WeType\\WETYPE_SERVER.exe",L"C:\\Logi\\logioptionsplus_agent.exe",L""}) {
        exe=*ownerName?ownerName:nullptr;
        readAny(0,0);
    }
    exe=good;
    assert(fake::gets==before);
    put(formats[effect],&copyOrLink,sizeof copyOrLink);
    auto bytes=readAny(MI_CLIP_FILES,sizeof payload);
    assert(!memcmp(bytes.get(),payload,sizeof payload));
    readAny(MI_CLIP_FILES,sizeof payload,all,1); // Image limit doesn't apply to files.
    // Actual Explorer format combination on a OneDrive-backed desktop.
    put(reg(L"FileContents"),&one,4);
    put(reg(L"FileGroupDescriptorW"),&one,4);
    auto mixed=readAny(MI_CLIP_FILES,sizeof payload);
    assert(!memcmp(mixed.get(),payload,sizeof payload));
    exe=L"C:\\elsewhere\\explorer.exe";readAny(0,0);exe=good;
    raceRead=true;
    for(int i=0;i<6;i++)readAny(0,0);
    assert(renders==3);
    raceRead=false;
    readAny(MI_CLIP_FILES,sizeof payload);
    auto manifest=std::vector<BYTE>(payload,payload+20);
    manifest.insert(manifest.end(),payload+27,payload+sizeof payload);
    bool called=false;
    offer=[&](const BYTE *names,size_t n,void *ctx,MIClipFileRead read) {
        assert(n==manifest.size() && !memcmp(names,manifest.data(),n));
        BYTE out[7];
        assert(!read(ctx,0,1,out,3) && read(ctx,0,0,out,4) && !read(ctx,0,4,out,4) &&
               read(ctx,0,4,out+4,3) && !memcmp(out,payload+20,7));
        called=true;return 1;
    };
    readAny(0,0);assert(called);
    offer={};
    const auto otherText=sandbox+L"\\two.txt";
    synthetic(otherText,"abc");
    reset();putDrop({a,otherText});
    for(auto f:{L"Shell IDList Array",L"FileContents",L"FileGroupDescriptorW",L"ZoneIdentifier"})
        put(reg(f),&one,4);
    raceRead=true;readAny(0,0);raceRead=false;
    assert(renders==4);
    renderOnClose=true;readAny(0,0);assert(renders==5);
    auto txt=readAny(MI_CLIP_FILES,43);
    assert(!memcmp(txt.get(),payload,27) && !memcmp(txt.get()+33,"two.txtabc",10));
    offer=[&](const BYTE *,size_t,void *ctx,MIClipFileRead read) {
        // Approval doesn't keep local files locked or authorize a replacement.
        assert(DeleteFileW(otherText.c_str()));
        synthetic(otherText,"replacement");
        BYTE out[3];
        assert(!read(ctx,1,0,out,3));
        return 1;
    };
    readAny(0,0);offer={};
    assert(DeleteFileW(otherText.c_str()));
    reset();putDrop({otherText});readAny(0,SIZE_MAX-2);
    constexpr DWORD point=FILE_ATTRIBUTE_REPARSE_POINT, cloudTag=0x9000601a;
    assert(localAttributes(point,cloudTag,true) && localAttributes(point,0x9000001a,true));
    assert(!localAttributes(point,cloudTag,false) && !localAttributes(point,IO_REPARSE_TAG_SYMLINK,true) &&
           !localAttributes(point,IO_REPARSE_TAG_MOUNT_POINT,true) &&
           !localAttributes(point|FILE_ATTRIBUTE_OFFLINE,cloudTag,true) &&
           !localAttributes(point|0x00040000u,cloudTag,true) &&
           !localAttributes(point|0x00400000u,cloudTag,true));
    reset();putDrop({a});put(formats[effect],&move,sizeof move);readAny(0,0);
    reset();putDrop({a});put(reg(L"FileContents"),&one,sizeof one);readAny(0,0);
    reset();putDrop({a});put(reg(L"FileGroupDescriptorW"),&one,sizeof one);readAny(0,0);
    reset();putDrop({a});put(reg(L"CanUploadToCloudClipboard"),&move,sizeof move);readAny(0,0);
    reset();putDrop({sandbox+L"\\WeType\\item.png"});readAny(0,0);
    reset();putDrop({sandbox+L"\\LogiOptionsPlus\\item.png"});readAny(0,0);
    reset();putDrop({a,a});readAny(0,SIZE_MAX);
    reset();putDrop(std::vector<wstring>(33,b));readAny(0,SIZE_MAX-1);
    reset();putDrop({sandbox});readAny(0,SIZE_MAX);
    reset();putDrop({a+L":secret"});readAny(0,SIZE_MAX);
    reset();putDrop({sandbox+L"\\..\\x.txt"});readAny(0,SIZE_MAX);
    // Validate path syntax in memory, without resolving any network target.
    assert(!localPath(L"\\\\server\\share\\report.txt") && !localPath(L"\\\\?\\GLOBALROOT\\Device"));
    auto link=sandbox+L"\\hard.txt";
    assert(CreateHardLinkW(link.c_str(),a.c_str(),nullptr));
    reset();putDrop({link});readAny(0,SIZE_MAX);
    assert(DeleteFileW(link.c_str()));
    reset();
    for(auto invalid:{L"CON",L"prn.dat",L"con .txt",L".",L"..",L"COM1.bin",L"NUL",L"LPT\u00b9.out",
                      L"a.webloc",L"a.inetloc",L"a.desktop",L"tmp.lnk",L"App.url",L"evil.scf",
                      L"..\\a",L"a.",L"b ",L"zero:ads",L"b\n",L"a/b"})
        assert(!filename(invalid));
    const BYTE duplicate[]={0,0,0,2,0,1,0,0,0,0,'a',0,1,0,0,0,0,'A'};
    assert(!ImageClip_WriteAny(sequence,MI_CLIP_FILES,duplicate,sizeof duplicate));
    for(size_t n=0;n<sizeof payload;n++)assert(!ImageClip_WriteAny(sequence,MI_CLIP_FILES,payload,n));
    auto extra=std::vector<BYTE>(payload,payload+sizeof payload);extra.push_back(1);
    assert(!ImageClip_WriteAny(sequence,MI_CLIP_FILES,extra.data(),extra.size()));
    assert(!exists(sandbox+L"\\MonitorInput"));
    auto publish=[&] { return ImageClip_WriteAny(sequence,MI_CLIP_FILES,payload,sizeof payload); };
    const auto root=sandbox+L"\\MonitorInput\\Clipboard";
    auto noBatches=[&] {
        WIN32_FIND_DATAW data;
        assert(FindFirstFileW((root+L"\\MI-*").c_str(),&data)==INVALID_HANDLE_VALUE &&
               GetLastError()==ERROR_FILE_NOT_FOUND);
    };
    assert(beginFiles && writeFiles && endFiles);
    auto begin=[&] { return beginFiles(sequence,manifest.data(),manifest.size()); };
    diskFree=freeReserve+6;
    assert(publish()==-1 && !begin());noBatches();
    diskFree=cacheBudget*2;
    assert(!beginFiles(sequence,manifest.data(),manifest.size()-1));
    {
        // Simulate abrupt process exit: close raw handles without invoking
        // Batch's rollback. Partial bytes must disappear with the last handle.
        auto *partial=static_cast<IncomingFiles *>(begin());
        assert(partial && writeFiles(partial,0,0,payload+20,3));
        const auto folder=root+L"\\"+guidName(partial->batch.index.id);
        partial->batch.committed=true;
        delete partial;
        assert(exists(folder) && !exists(folder+L"\\\u62a5\u544a.txt") && !exists(folder+L"\\empty.bin"));
        cleanExpired(root,timestamp()+day+1000);
        noBatches();
    }
    void *transfer=begin();
    assert(transfer && !writeFiles(transfer,0,1,payload+20,3));
    assert(writeFiles(transfer,0,0,payload+20,3) && !endFiles(transfer,0));
    noBatches();
    transfer=begin();
    assert(transfer && !endFiles(transfer,1)); // Truncation
    noBatches();
    transfer=begin();
    assert(transfer && writeFiles(transfer,0,0,payload+20,7));
    sequence++;
    assert(!endFiles(transfer,1)); // A new local copy takes precedence
    noBatches();
    transfer=begin();
    assert(transfer && writeFiles(transfer,0,0,payload+20,4) &&
           writeFiles(transfer,0,4,payload+24,3) && endFiles(transfer,1));
    assert(content.count(CF_HDROP) && cacheRoom(root,cacheBudget-7) && !cacheRoom(root,cacheBudget-6));
    reset();
    cleanExpired(root,timestamp()+day+1000);
    noBatches();
    denyAtCommit=true;
    assert(!publish());denyAtCommit=false;
    noBatches();
    raceOpen=true;assert(!publish());raceOpen=false;
    noBatches();
    failPublish=formats[cloud];assert(!publish() && content.empty());failPublish=0;
    noBatches();
    assert(publish());
    assert(firstPublished==CF_HDROP && content.count(formats[effect]) &&
           content.count(formats[marker]) && content.count(formats[cloud]));
    before=fake::gets;
    readAny(0,0);assert(fake::gets==before);
    std::vector<wstring> paths;
    auto handle=content.at(CF_HDROP);
    assert(dropPaths(static_cast<const BYTE *>(GlobalLock(handle)),GlobalSize(handle),paths));
    GlobalUnlock(handle);
    assert(paths.size()==2 && paths[0].find(root+L"\\MI-{")==0);
    const auto folder=paths.front().substr(0,paths.front().rfind(L'\\'));
    {
        Handle zone,body,emptyFile;
        char tag[64]={},text[8]={};
        constexpr char expected[]="[ZoneTransfer]\r\nZoneId=3\r\n";
        assert(zone.open(paths[0]+L":Zone.Identifier",GENERIC_READ,FILE_SHARE_READ) &&
               zone.read(tag,sizeof expected-1) && !strcmp(tag,expected));
        assert(body.open(paths[0],GENERIC_READ,FILE_SHARE_READ) && body.read(text,7) && !memcmp(text,payload+20,7));
        assert(emptyFile.open(paths[1],GENERIC_READ,FILE_SHARE_READ) && GetFileSize(emptyFile.h,nullptr)==0);
    }
    reset();putDrop(paths);readAny(0,0);reset();
    cleanExpired(root,timestamp()+day/2);
    assert(exists(paths[0]) && exists(paths[1]));
    auto other=folder+L"\\keep.txt";
    synthetic(other,"keep");
    {
        Handle edit;
        assert(edit.open(paths[1],GENERIC_WRITE,0) && edit.write("edit",4));
    }
    cleanExpired(root,timestamp()+day+1000);
    assert(!exists(paths[0]) && exists(paths[1]) && exists(other));
    assert(DeleteFileW(paths[1].c_str()) && DeleteFileW(other.c_str()));
    cleanExpired(root,timestamp()+day+1000);
    noBatches();
    assert(RemoveDirectoryW(root.c_str()) && RemoveDirectoryW((sandbox+L"\\MonitorInput").c_str()));
    assert(DeleteFileW(a.c_str()) && DeleteFileW(b.c_str()) && RemoveDirectoryW(sandbox.c_str()));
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
    reset();testCompressedPixels(png.get(),n);png.get()[16]=0x7f;put(reg(L"PNG"),png.get(),n);
    readPNG(false,1024,&over);assert(over==1025);
    assert(!ImageClip_Write(sequence,png.get(),n) && empties==3);
    reset();testText();testFiles();
    reset();ImageClip_Close();assert(!listening && !opened && !checkReplacement && !beginFiles && !writeFiles && !endFiles);
    puts("Synthetic PNG, DIB, text and files, privacy, commit races, cache cleanup and limits passed.");
    return 0;
}
