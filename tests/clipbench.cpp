// Optional Windows microbenchmark. Compile and link like tests/imageclip.cpp.
// The only data is generated here. All clipboard calls are redirected to fake::.
#define main imageclip_regression_suite
#include "imageclip.cpp"
#undef main
#include <algorithm>
#include <chrono>

template<class F> static double median(F operation) {
    using Clock=std::chrono::steady_clock;
    std::array<double,5> samples;
    operation();
    for(auto &sample:samples) {
        auto start=Clock::now();
        operation();
        sample=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    }
    std::sort(samples.begin(),samples.end());
    return samples[samples.size()/2];
}

static void run(UINT w,UINT h) {
    using namespace fake;
    // A mostly flat desktop with a sidebar, text-like strokes and a band
    // of higher entropy pixels. Never capture a user's screen.
    BITMAPINFOHEADER header={};
    header.biSize=sizeof header;header.biWidth=w;header.biHeight=-LONG(h);
    header.biPlanes=1;header.biBitCount=32;
    std::vector<BYTE> dib(sizeof header+w*h*4);
    memcpy(dib.data(),&header,sizeof header);
    BYTE *p=dib.data()+sizeof header;
    uint32_t state=0x12345678u;
    for(UINT y=0;y<h;y++)for(UINT x=0;x<w;x++,p+=4) {
        state=state*1664525u+1013904223u;
        bool stroke=y%23<13 && x%10<6 && (x/10*41+y/23*13+x%10+y%23)%17<9;
        if(y<h/8) {
            p[0]=BYTE(x/4+(state>>28));
            p[1]=BYTE(y+(state>>28));p[2]=BYTE((x+y)/8+(state>>26));
        } else {
            p[0]=p[1]=p[2]=stroke?55:x<w/5?226:251;
        }
        p[3]=255;
    }
    put(CF_DIB,dib.data(),dib.size());
    // Always feed the same 32-bit PNG to both versions, independent of the
    // DIB encoder's choice of channels or filters.
    size_t n=0;
    Bytes png;
    {
        Codec codec;assert(codec.ready());
        Image source;
        source.w=w;source.h=h;
        source.pixels.reset(static_cast<BYTE *>(malloc(source.size())));
        assert(source.pixels);
        memcpy(source.pixels.get(),dib.data()+sizeof header,source.size());
        png=encodePNG(source,maxPNG,n);
        assert(png);
    }
    size_t transferred=0;
    auto read=[&] { readPNG(true,maxPNG,&transferred); };
    double inputDIB=median(read);
    size_t converted=transferred;
    reset();
    put(reg(L"PNG"),png.get(),n);
    put(CF_DIB,dib.data(),dib.size());
    double inputPNG=median(read);
    double output=median([&] { assert(ImageClip_Write(sequence,png.get(),n)); });
    reset();
    printf("%ux%u, PNG %zu B, DIB as PNG %zu B, median ms: read DIB %.2f, read PNG %.2f, write %.2f\n",
           w,h,n,converted,inputDIB,inputPNG,output);
    fflush(stdout);
}

int main() {
    assert(ImageClip_Init(fake::hwnd));
    run(800,450);run(1920,1080);run(3840,2160);
    ImageClip_Close();
}
