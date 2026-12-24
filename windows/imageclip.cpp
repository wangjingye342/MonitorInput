// Keep the clipboard locked only while taking a snapshot or publishing
// prepared handles. Codecs run outside that lock on the transport workers.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include "imageclip.h"
#include "clipitems.h"
#ifndef MI_CLIP_CONFLICT_MOCK
#include "clipconflict.h"
#endif
#include "../shared/clipboard.h"
#include "../shared/clip_png.h"
#include <wincodec.h>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {
constexpr size_t maxPNG=50u*1024*1024,maxDIB=140u*1024*1024;
const WCHAR *const names[]={
    L"PNG",L"image/png",L"MonitorInput.Image.v1",
    L"CanIncludeInClipboardHistory",L"CanUploadToCloudClipboard",
    L"Preferred DropEffect",
    L"ExcludeClipboardContentFromMonitorProcessing",L"Clipboard Viewer Ignore",
    L"DisableClipboardHistory",L"DisableCloudClipboard",
    L"FileGroupDescriptor",L"FileGroupDescriptorW",L"FileContents",
    L"FileName",L"FileNameW",L"Shell IDList Array",
    L"JFIF",L"GIF",L"image/jpeg",L"image/gif",L"image/webp",L"image/tiff"
};
enum { pngFormat,mimeFormat,marker,history,cloud,effect,exclude,ignoreViewer,
       privateHistory,privateCloud,descriptor,descriptorW,fileContents,firstShell,
       fileNameWide,shellList,firstImage };
UINT formats[sizeof names/sizeof names[0]];
std::atomic<HWND> owner{nullptr};

struct Free { void operator()(void *p) const { free(p); } };
using Bytes=std::unique_ptr<BYTE,Free>;
struct Image {
    UINT w=0,h=0;
    Bytes pixels;
    // WIC decodes to BGRA. An opaque DIB can stay packed as 24-bit BGR.
    UINT channels=4;
    UINT stride() const { return w*channels; }
    UINT size() const { return stride()*h; }
};
bool validSize(UINT w,UINT h) {
    return w && h && w<=16384 && h<=16384 && uint64_t(w)*h<=32000000;
}

struct Clipboard {
    bool opened=false;
    ~Clipboard() { if(opened)CloseClipboard(); }
    bool open(uint64_t expected) {
        for(int i=0;i<16;i++) {
            HWND hwnd=owner.load();
            if(!hwnd || !expected || expected!=ImageClip_Sequence())return false;
            if(OpenClipboard(hwnd)) {
                opened=true;
                return owner.load()==hwnd && expected==ImageClip_Sequence();
            }
            if (i<15) Sleep(i<5 ? 12 : 48);
        }
        return false;
    }
};

struct Locked {
    HANDLE handle;
    const BYTE *data;
    explicit Locked(UINT format):handle(GetClipboardData(format)),
        data(handle?static_cast<const BYTE *>(GlobalLock(handle)):nullptr) {}
    ~Locked() { if(data)GlobalUnlock(handle); }
};

bool policyAllows(int index,bool copy=false) {
    if(!IsClipboardFormatAvailable(formats[index]))return true;
    Locked policy(formats[index]);
    DWORD value=0;
    if(!policy.data || GlobalSize(policy.handle)<sizeof value)return false;
    memcpy(&value,policy.data,sizeof value);
    // Explorer may advertise COPY | LINK. We only ever copy the bytes.
    return value==1 || (copy && value==5);
}

// Classify the whole item before requesting a payload. A disabled type must
// never be exported through a lower-priority preview or text representation.
UINT itemFormat(int enabled,int &kind) {
    if(IsClipboardFormatAvailable(CF_OWNERDISPLAY) || IsClipboardFormatAvailable(formats[marker]))return 0;
    for(size_t i=exclude;i<descriptor;i++)
        if(IsClipboardFormatAvailable(formats[i]))return 0;
    if(!policyAllows(history) || !policyAllows(cloud))return 0;
    // Windows enumerates an original DIB before synthesized alternatives.
    UINT dib=0,f=0;
    SetLastError(ERROR_SUCCESS);
    while((f=EnumClipboardFormats(f))) {
        if(f>=CF_PRIVATEFIRST && f<=CF_PRIVATELAST)return 0;
        if(!dib && (f==CF_DIB || f==CF_DIBV5))dib=f;
    }
    if(GetLastError()!=ERROR_SUCCESS)return 0;
    // Explorer on a OneDrive desktop advertises virtual descriptors even
    // for resident files. Accept only its real path list, never FileContents.
    bool virtualFiles=IsClipboardFormatAvailable(formats[descriptor]) ||
        IsClipboardFormatAvailable(formats[descriptorW]) || IsClipboardFormatAvailable(formats[fileContents]);
    if(IsClipboardFormatAvailable(CF_HDROP)) {
        if(!(enabled&MI_CLIP_FILES) || (virtualFiles && !IsClipboardFormatAvailable(formats[shellList])) ||
           !clipitems::fileOwner(GetClipboardOwner(),virtualFiles) || !policyAllows(effect,true))return 0;
        kind=MI_CLIP_FILES;
        return CF_HDROP;
    }
    if(virtualFiles)return 0;
    for(size_t i=firstShell;i<firstImage;i++)
        if(IsClipboardFormatAvailable(formats[i]))return 0;
    UINT image=IsClipboardFormatAvailable(formats[pngFormat])?formats[pngFormat]:
               IsClipboardFormatAvailable(formats[mimeFormat])?formats[mimeFormat]:dib;
    if(image) {
        if(!(enabled&MI_CLIP_IMAGE))return 0;
        kind=MI_CLIP_IMAGE;
        return image;
    }
    if(IsClipboardFormatAvailable(CF_BITMAP) || IsClipboardFormatAvailable(CF_TIFF) ||
       IsClipboardFormatAvailable(CF_ENHMETAFILE) || IsClipboardFormatAvailable(CF_METAFILEPICT))return 0;
    for(size_t i=firstImage;i<sizeof formats/sizeof formats[0];i++)
        if(IsClipboardFormatAvailable(formats[i]))return 0;
    if(!(enabled&MI_CLIP_TEXT) || !IsClipboardFormatAvailable(CF_UNICODETEXT))return 0;
    kind=MI_CLIP_TEXT;
    return CF_UNICODETEXT;
}

template<class T> struct Com {
    T *p=nullptr;
    T *operator->() const { return p; }
    ~Com() { if(p)p->Release(); }
};

struct Codec {
    HRESULT init=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    ~Codec() { if(SUCCEEDED(init))CoUninitialize(); }
    bool ready() const { return SUCCEEDED(init) || init==RPC_E_CHANGED_MODE; }
};

UINT big32(const BYTE *p) {
    return (UINT(p[0])<<24)|(UINT(p[1])<<16)|(UINT(p[2])<<8)|p[3];
}

// WIC tolerates some damaged PNGs. Check each PNG chunk's CRC before
// accepting it so a bad transfer never replaces a valid local clipboard.
UINT chunkCRC(const BYTE *p,size_t count) {
    // Slicing-by-eight evaluates eight independent table lookups per word.
    // CRC32 instructions on x86 use a different polynomial than PNG.
    static const auto table=[] {
        std::array<std::array<UINT,256>,8> values{};
        for(UINT i=0;i<256;i++) {
            UINT v=i;
            for(auto &part:values) {
                for(int j=0;j<8;j++)v=(v>>1)^((v&1)?0xedb88320u:0u);
                part[i]=v;
            }
        }
        return values;
    }();
    UINT crc=~0u;
    while(count>=8) {
        UINT first;
        memcpy(&first,p,4); // little-endian, input can be unaligned
        first^=crc;
        crc=table[7][first&255]^table[6][(first>>8)&255]^
            table[5][(first>>16)&255]^table[4][first>>24]^
            table[3][p[4]]^table[2][p[5]]^table[1][p[6]]^table[0][p[7]];
        p+=8;
        count-=8;
    }
    while(count--)crc=(crc>>8)^table[0][(crc^*p++)&255];
    return ~crc;
}

// Check framing and expansion bounds before WIC. Clipboard HGLOBALs may
// contain padding after IEND. Never pass it to the decoder or another peer.
size_t pngSize(const BYTE *p,size_t n,bool &tooLarge) {
    if(!p || n<45 || memcmp(p,"\x89PNG\r\n\x1a\n\0\0\0\rIHDR",16))return 0;
    if(!validSize(big32(p+16),big32(p+20))) { tooLarge=true;return 0; }
    bool idat=false;
    for(size_t pos=8;pos<=n-12;) {
        UINT len=big32(p+pos);
        if(len>n-pos-12)return 0;
        const BYTE *type=p+pos+4;
        if(!memcmp(type,"acTL",4) || chunkCRC(type,len+4)!=big32(type+4+len))return 0;
        if(!memcmp(type,"IHDR",4) && pos!=8)return 0;
        if(!memcmp(type,"IDAT",4))idat=true;
        if(!memcmp(type,"IEND",4))return idat && !len ? pos+12 : 0;
        pos+=len+12;
    }
    return 0;
}

bool decodePNG(const BYTE *p,size_t n,Image &out,bool &tooLarge) {
    size_t len=pngSize(p,n,tooLarge);
    if(!len || len>maxDIB)return false;
    Com<IWICImagingFactory> factory;
    Com<IWICStream> stream;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICBitmapSource> bgra;
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
                               IID_IWICImagingFactory,reinterpret_cast<void **>(&factory.p))) ||
       FAILED(factory->CreateStream(&stream.p)) ||
       FAILED(stream->InitializeFromMemory(const_cast<BYTE *>(p),DWORD(len))) ||
       FAILED(CoCreateInstance(CLSID_WICPngDecoder,nullptr,CLSCTX_INPROC_SERVER,
                               IID_IWICBitmapDecoder,reinterpret_cast<void **>(&decoder.p))) ||
       FAILED(decoder->Initialize(stream.p,WICDecodeMetadataCacheOnDemand)) ||
       FAILED(decoder->GetFrame(0,&frame.p)) || FAILED(frame->GetSize(&out.w,&out.h)) ||
       out.w!=big32(p+16) || out.h!=big32(p+20) ||
       FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA,frame.p,&bgra.p)))return false;
    out.pixels.reset(static_cast<BYTE *>(malloc(out.size())));
    return out.pixels && SUCCEEDED(bgra->CopyPixels(nullptr,out.stride(),out.size(),out.pixels.get()));
}

// Normalize to one PNG containing just the pixels. Do not forward ancillary
// text, local filenames, ICC payloads or private application chunks.
Bytes encodePNG(const Image &image,size_t limit,size_t &length) {
    Com<IStream> stream;
    Com<IWICBitmapEncoder> encoder;
    Com<IWICBitmapFrameEncode> frame;
    Com<IPropertyBag2> options;
    const auto input=image.channels==3 ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    WICPixelFormatGUID format=input;
    STATSTG stat={};
    if(FAILED(CreateStreamOnHGlobal(nullptr,TRUE,&stream.p)) ||
       FAILED(CoCreateInstance(CLSID_WICPngEncoder,nullptr,CLSCTX_INPROC_SERVER,
                               IID_IWICBitmapEncoder,reinterpret_cast<void **>(&encoder.p))) ||
       FAILED(encoder->Initialize(stream.p,WICBitmapEncoderNoCache)) ||
       FAILED(encoder->CreateNewFrame(&frame.p,&options.p)))return {};
    // WIC's adaptive filter tries five predictors for every row. Most desktop
    // captures have long vertical runs of identical colors and UI elements.
    if(options.p && image.channels==3) {
        PROPBAG2 property={};
        property.pstrName=const_cast<WCHAR *>(L"FilterOption");
        VARIANT value={};
        value.vt=VT_UI1;
        value.bVal=WICPngFilterUp;
        options->Write(1,&property,&value); // optional, otherwise WIC defaults
    }
    if(FAILED(frame->Initialize(options.p)) ||
       FAILED(frame->SetSize(image.w,image.h)) || FAILED(frame->SetPixelFormat(&format)) ||
       !IsEqualGUID(format,input) ||
       FAILED(frame->WritePixels(image.h,image.stride(),image.size(),image.pixels.get())) ||
       FAILED(frame->Commit()) || FAILED(encoder->Commit()) ||
       FAILED(stream->Stat(&stat,STATFLAG_NONAME)))return {};
    if(stat.cbSize.QuadPart>limit) { length=limit+1;return {}; }
    ULONG n=stat.cbSize.LowPart,got=0;
    Bytes png(static_cast<BYTE *>(malloc(n)));
    if(!png || FAILED(stream->Seek({},STREAM_SEEK_SET,nullptr)) ||
       FAILED(stream->Read(png.get(),n,&got)) || got!=n)return {};
    length=n;
    return png;
}

void packBGR(BYTE *dst,const BYTE *bgra,UINT width) {
    for(UINT x=0;x<width;x++,bgra+=4,dst+=3)memcpy(dst,bgra,3);
}

bool decodeDIB(const BYTE *p,size_t n,Image &out,bool &tooLarge) {
    BITMAPINFOHEADER h;
    if(n<sizeof h)return false;
    memcpy(&h,p,sizeof h);
    if((h.biSize!=40 && h.biSize!=52 && h.biSize!=56 && h.biSize!=108 && h.biSize!=124) ||
       h.biSize>n || h.biPlanes!=1 || (h.biBitCount!=24 && h.biBitCount!=32) ||
       (h.biCompression!=BI_RGB && h.biCompression!=BI_BITFIELDS) ||
       h.biWidth<=0 || !h.biHeight)return false;
    out.w=UINT(h.biWidth);
    out.h=UINT(h.biHeight<0?-int64_t(h.biHeight):h.biHeight);
    if(!validSize(out.w,out.h)) { tooLarge=true;return false; }
    size_t offset=h.biSize+size_t(h.biClrUsed)*4;
    bool alpha=false;
    if(h.biCompression==BI_BITFIELDS) {
        if(h.biBitCount!=32 || n<52)return false;
        if(h.biSize==40)offset+=12;
        DWORD masks[4]={};
        memcpy(masks,p+40,h.biSize>=56?16:12);
        if(masks[0]!=0xff0000 || masks[1]!=0xff00 || masks[2]!=0xff ||
           (masks[3] && masks[3]!=0xff000000))return false;
        alpha=masks[3]!=0;
    }
    UINT bpp=h.biBitCount/8,row=(out.w*bpp+3)&~3u;
    if(offset>n || n-offset<size_t(row)*out.h)return false;
    if(h.biSize==sizeof(BITMAPV5HEADER)) {
        BITMAPV5HEADER v;
        memcpy(&v,p,sizeof v);
        if(v.bV5ProfileSize && v.bV5ProfileData<offset+size_t(row)*out.h)return false;
    }
    // Opaque screenshots need no alpha channel on the wire. With BI_RGB,
    // a zero-filled reserved channel also denotes opaque BGRX. An explicit
    // alpha mask must retain zero alpha (including fully transparent images).
    bool opaque=bpp==3;
    if(bpp==4) {
        const BYTE first=p[offset+3];
        opaque=first==255 || (!alpha && first==0);
        for(size_t i=offset+7,end=offset+size_t(row)*out.h;opaque && i<end;i+=4)
            if(p[i]!=first)opaque=false;
    }
    out.channels=opaque ? 3 : 4;
    out.pixels.reset(static_cast<BYTE *>(malloc(out.size())));
    if(!out.pixels)return false;
    for(UINT y=0;y<out.h;y++) {
        const BYTE *src=p+offset+(h.biHeight<0?y:out.h-1-y)*row;
        BYTE *dst=out.pixels.get()+y*out.stride();
        if(out.channels==bpp)memcpy(dst,src,out.stride());
        else packBGR(dst,src,out.w);
    }
    return true;
}

struct Block {
    HGLOBAL mem=nullptr;
    ~Block() { if(mem)GlobalFree(mem); }
    BYTE *allocate(size_t n) {
        mem=GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT,n);
        return mem?static_cast<BYTE *>(GlobalLock(mem)):nullptr;
    }
    bool copy(const void *p,size_t n) {
        BYTE *q=allocate(n);
        if(!q)return false;
        memcpy(q,p,n);
        GlobalUnlock(mem);
        return true;
    }
    bool publish(UINT format) {
        if(!SetClipboardData(format,mem))return false;
        mem=nullptr;
        return true;
    }
};

bool makeDIB(const Image &image,Block &dib,Block &v5) {
    if(image.channels!=4)return false;
    bool transparent=false;
    for(UINT i=3;i<image.size();i+=4)if(image.pixels.get()[i]!=255) { transparent=true;break; }
    UINT row=(image.w*3+3)&~3u;
    BYTE *classic=dib.allocate(sizeof(BITMAPINFOHEADER)+row*image.h);
    if(!classic)return false;
    BITMAPINFOHEADER *h=reinterpret_cast<BITMAPINFOHEADER *>(classic);
    h->biSize=sizeof *h;h->biWidth=image.w;h->biHeight=image.h;
    h->biPlanes=1;h->biBitCount=24;h->biSizeImage=row*image.h;
    for(UINT y=0;y<image.h;y++) {
        const BYTE *s=image.pixels.get()+y*image.stride();
        BYTE *d=classic+sizeof *h+(image.h-1-y)*row;
        if(!transparent) { packBGR(d,s,image.w);continue; }
        for(UINT x=0;x<image.w;x++,s+=4,d+=3)
            for(UINT c=0;c<3;c++)d[c]=BYTE(255-((255-s[c])*s[3]+127)/255);
    }
    GlobalUnlock(dib.mem);
    if(!transparent)return true;
    BYTE *rgba=v5.allocate(sizeof(BITMAPV5HEADER)+image.size());
    if(!rgba)return false;
    BITMAPV5HEADER *v=reinterpret_cast<BITMAPV5HEADER *>(rgba);
    v->bV5Size=sizeof *v;v->bV5Width=image.w;v->bV5Height=image.h;
    v->bV5Planes=1;v->bV5BitCount=32;v->bV5Compression=BI_BITFIELDS;
    v->bV5RedMask=0xff0000;v->bV5GreenMask=0xff00;v->bV5BlueMask=0xff;
    v->bV5AlphaMask=0xff000000;v->bV5CSType=0x73524742; // LCS_sRGB
    v->bV5Intent=LCS_GM_IMAGES;v->bV5SizeImage=image.size();
    for(UINT y=0;y<image.h;y++)
        memcpy(rgba+sizeof *v+(image.h-1-y)*image.stride(),image.pixels.get()+y*image.stride(),image.stride());
    GlobalUnlock(v5.mem);
    return true;
}

int publishClipboard(uint64_t expected,int kind,Block &encoded,Block &dib,Block &v5,
                     clipitems::Batch *files=nullptr) {
    Block mark,noCloud,copy;
    const DWORD version=1,zero=0,copyOnly=1;
    if(!mark.copy(&version,sizeof version) || !noCloud.copy(&zero,sizeof zero) ||
       (files && !copy.copy(&copyOnly,sizeof copyOnly)))return 0;
    Clipboard clipboard;
    if(!clipboard.open(expected) || !mi_clip_can_write() || !owner.load() ||
       expected!=ImageClip_Sequence() || !EmptyClipboard())return 0;
    bool ok=false;
    if(kind==MI_CLIP_TEXT)ok=encoded.publish(CF_UNICODETEXT);
    else if(kind==MI_CLIP_FILES)ok=encoded.publish(CF_HDROP) && copy.publish(formats[effect]);
    else {
        // Some paste targets inspect only the first format. Prefer DIB for
        // screenshots and lossless PNG when the source has alpha.
        bool bitmap=false,transparent=v5.mem!=nullptr;
        if(!transparent)bitmap=dib.publish(CF_DIB);
        ok=encoded.publish(formats[pngFormat]);
        if(transparent) {
            v5.publish(CF_DIBV5);
            bitmap=dib.publish(CF_DIB);
        }
        ok=ok && bitmap;
    }
    if(!ok || !noCloud.publish(formats[cloud]) || !mark.publish(formats[marker])) {
        EmptyClipboard();
        return 0;
    }
    uint64_t published=ImageClip_Sequence();
    if(!CloseClipboard())return 0;
    clipboard.opened=false;
    if(files)files->commit();
    // Closing may synthesize additional native formats. Count them as part
    // of our write only while the same owner and marker are still present.
    uint64_t closed=ImageClip_Sequence();
    if(closed!=published && GetClipboardOwner()==owner.load() &&
       IsClipboardFormatAvailable(formats[marker]) && closed==ImageClip_Sequence())published=closed;
    mi_clip_committed(published);
    return 1;
}

struct IncomingFiles {
    uint64_t expected;
    clipitems::Batch batch;
    std::vector<BYTE> drop;
    explicit IncomingFiles(uint64_t seq):expected(seq) {}
    bool current() const {
        return expected && owner.load() && expected==ImageClip_Sequence() && mi_clip_can_write();
    }
    int prepare(const BYTE *data,size_t length,bool manifest) {
        Codec com;
        if(!com.ready() || !current())return 0;
        return batch.prepare(data,length,drop,manifest);
    }
    int publish() {
        Block encoded,dib,v5;
        return current() && batch.finish() && encoded.copy(drop.data(),drop.size()) &&
               publishClipboard(expected,MI_CLIP_FILES,encoded,dib,v5,&batch);
    }
    static void *begin(uint64_t seq,const BYTE *manifest,size_t n) try {
        std::unique_ptr<IncomingFiles> incoming(new IncomingFiles(seq));
        return incoming->prepare(manifest,n,true)==1 ? incoming.release() : nullptr;
    } catch(...) { return nullptr; }
    static int write(void *ctx,unsigned i,uint64_t offset,const BYTE *data,size_t n) {
        auto *incoming=static_cast<IncomingFiles *>(ctx);
        return incoming->current() && incoming->batch.append(i,offset,data,n);
    }
    static int end(void *ctx,int commit) try {
        std::unique_ptr<IncomingFiles> incoming(static_cast<IncomingFiles *>(ctx));
        return commit && incoming->publish();
    } catch(...) { return 0; }
};
}

BOOL ImageClip_Init(HWND hwnd) {
    if(!hwnd)return FALSE;
    if(owner.load())return owner.load()==hwnd;
    for(size_t i=0;i<sizeof formats/sizeof formats[0];i++) {
        if(formats[i])continue;
        formats[i]=RegisterClipboardFormatW(names[i]);
        if(!formats[i])return FALSE;
    }
    if(!AddClipboardFormatListener(hwnd))return FALSE;
    owner.store(hwnd);
    mi_clip_file_sink(IncomingFiles::begin,IncomingFiles::write,IncomingFiles::end);
    mi_clip_watch_replacement([](uint64_t previous,uint64_t current)->int {
        return ImageClip_WeTypeReplacement(previous,current) ? 1 : 0;
    });
    return TRUE;
}

void ImageClip_Cleanup(void) {
    static std::atomic<bool> pending{false};
    if(pending.exchange(true))return;
    if(!QueueUserWorkItem([](void *)->DWORD {
        try {
            Codec com;
            clipitems::Parents guard;
            std::wstring root;
            if(com.ready() && clipitems::cacheRoot(guard,root,false))
                clipitems::cleanExpired(root,clipitems::timestamp());
        } catch(...) { /* Leave an unreachable batch in place. */ }
        pending.store(false);
        return 0;
    },nullptr,WT_EXECUTEDEFAULT))pending.store(false);
}

void ImageClip_Close(void) {
    mi_clip_file_sink(nullptr,nullptr,nullptr);
    mi_clip_watch_replacement(nullptr);
    HWND hwnd=owner.exchange(nullptr);
    if(hwnd)RemoveClipboardFormatListener(hwnd);
}

uint64_t ImageClip_Sequence(void) { return GetClipboardSequenceNumber(); }

unsigned char *ImageClip_ReadAny(uint64_t expected,size_t limit,int enabled,int *kind,size_t *length) try {
    if(!length || !kind)return nullptr;
    *length=0;*kind=0;
    if(!enabled || !limit || limit>maxPNG)return nullptr;
    UINT format;
    size_t n=0;
    Bytes raw;
    HWND original=nullptr;
    // OLE may increment the sequence while rendering Preferred DropEffect
    // or CF_HDROP without delivering another notification. Resample from
    // scratch, never reuse a payload obtained under a different sequence.
    static thread_local uint64_t retrySequence=0;
    static thread_local int attempts=0;
    if(expected!=retrySequence)attempts=0;
    retrySequence=0;
    auto changed=[&](bool afterClose=false) {
        uint64_t current=ImageClip_Sequence();
        if(current==expected)return false;
        if(*kind!=MI_CLIP_FILES || !current || original!=GetClipboardOwner() ||
           !clipitems::fileOwner(original,true))return true;
        if(afterClose) {
            // Once the lock has been released, the same Explorer window may
            // own a different copy. Retry only for an identical file list.
            Clipboard check;
            int candidate=0;
            if(!check.open(current) || original!=GetClipboardOwner() ||
               itemFormat(enabled,candidate)!=CF_HDROP)return true;
            Locked list(CF_HDROP);
            if(!list.data || GlobalSize(list.handle)!=n || memcmp(list.data,raw.get(),n))return true;
        }
        if(current!=ImageClip_Sequence())return true;
        retrySequence=current;
        if(attempts<3) { ++attempts;mi_clip_rendered(expected,current); }
        return true;
    };
    {
        Clipboard clipboard;
        if(!clipboard.open(expected))return nullptr;
        original=GetClipboardOwner();
        if(!(format=itemFormat(enabled,*kind)) || changed())return nullptr;
        // A delayed-render clipboard owner may spend most of the time in
        // GetClipboardData. Notify via PostMessage before making that call.
        mi_clip_preparing(expected,*kind);
        Locked data(format);
        if(changed() || !data.data)return nullptr;
        n=GlobalSize(data.handle);
        if(!n)return nullptr;
        if(*kind==MI_CLIP_FILES && n>clipitems::maxDrop) { *length=SIZE_MAX;return nullptr; }
        // CRLF pairs can occupy four bytes per UTF-8 LF, plus NUL and heap padding.
        if(n>maxDIB || (*kind==MI_CLIP_TEXT && n>clipitems::textLimit*4+64)) {
            *length=limit+1;return nullptr;
        }
        raw.reset(static_cast<BYTE *>(malloc(n)));
        if(!raw)return nullptr;
        memcpy(raw.get(),data.data,n);
    }
    if(!owner.load() || changed(true))return nullptr;
    Bytes out;
    if(*kind==MI_CLIP_TEXT)out.reset(clipitems::readText(raw.get(),n,limit,*length));
    else if(*kind==MI_CLIP_FILES)out.reset(clipitems::readFiles(raw.get(),n,expected,*length));
    else {
        Codec codec;
        if(!codec.ready())return nullptr;
        Image image;
        bool large=false;
        bool dib=format==CF_DIB || format==CF_DIBV5;
        if(!(dib?decodeDIB(raw.get(),n,image,large):decodePNG(raw.get(),n,image,large))) {
            if(large)*length=limit+1;
            return nullptr;
        }
        // WIC has verified the complete image and the chunk CRCs were
        // checked above. Keep compressed pixels in the snapshot when safe.
        const size_t cleaned=dib?0:mi_clip_clean_png(raw.get(),raw.get(),n);
        if(cleaned && cleaned<=limit) {
            *length=cleaned;
            out=std::move(raw);
        } else {
            raw.reset();
            out=encodePNG(image,limit,*length);
        }
    }
    if(!owner.load() || expected!=ImageClip_Sequence()) { *length=0;return nullptr; }
    return out.release();
} catch(...) {
    *length=0;
    return nullptr;
}

unsigned char *ImageClip_Read(uint64_t expected,size_t limit,size_t *length) {
    int kind;
    return ImageClip_ReadAny(expected,limit,MI_CLIP_IMAGE,&kind,length);
}

int ImageClip_WriteAny(uint64_t expected,int kind,const unsigned char *data,size_t length) try {
    if(!expected || !owner.load() || !data || !length || length>maxPNG ||
       expected!=ImageClip_Sequence() || !mi_clip_can_write())return 0;
    Block encoded,dib,v5;
    if(kind==MI_CLIP_TEXT) {
        auto text=clipitems::writeText(data,length);
        if(text.empty() || !encoded.copy(text.c_str(),(text.size()+1)*sizeof(WCHAR)))return 0;
    } else if(kind==MI_CLIP_FILES) {
        IncomingFiles incoming(expected);
        int result=incoming.prepare(data,length,false);
        return result==1 ? incoming.publish() : result;
    } else if(kind==MI_CLIP_IMAGE) {
        Codec codec;
        Image image;
        bool large=false;
        if(!codec.ready() || !decodePNG(data,length,image,large))return 0;
        size_t n=mi_clip_clean_png(nullptr,data,length);
        if(n) {
            BYTE *dest=encoded.allocate(n);
            if(!dest)return 0;
            size_t copied=mi_clip_clean_png(dest,data,length);
            GlobalUnlock(encoded.mem);
            if(copied!=n)return 0;
        } else {
            Bytes clean=encodePNG(image,maxPNG,n);
            if(!clean || !encoded.copy(clean.get(),n))return 0;
        }
        if(!makeDIB(image,dib,v5))return 0;
    } else return 0;
    return publishClipboard(expected,kind,encoded,dib,v5);
} catch(...) {
    return 0;
}

int ImageClip_Write(uint64_t expected,const unsigned char *png,size_t length) {
    return ImageClip_WriteAny(expected,MI_CLIP_IMAGE,png,length);
}
