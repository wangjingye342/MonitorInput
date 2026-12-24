#pragma once
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __APPLE__
#include <zlib.h>
#endif

static inline uint32_t mi_png_word(const unsigned char *b) {
    return (uint32_t)b[0]<<24 | (uint32_t)b[1]<<16 | (uint32_t)b[2]<<8 | b[3];
}

// After a complete native decode, reuse only the compressed pixels from a
// simple RGB/RGBA PNG. No private ancillary chunks, orientation, extra images
// or trailing memory from a clipboard handle are copied. Zero means re-encode
// the decoded bitmap. dst may be src, NULL for sizing, or a separate buffer.
// Windows checks every chunk's CRC before WIC; ImageIO may skip that check.
static inline size_t mi_clip_clean_rgb(unsigned char *dst,const unsigned char *src,size_t n,int known_srgb) {
    if (!src || n<57 || memcmp(src,"\x89PNG\r\n\x1a\n\0\0\0\rIHDR",16)) return 0;
    const uint32_t w=mi_png_word(src+16),h=mi_png_word(src+20);
    if (!w || !h || w>16384 || h>16384 || w*h>32000000 || src[24]!=8 ||
        (src[25]!=2 && src[25]!=6) || src[26] || src[27] || src[28]) return 0;
    size_t out=8;
    int pixels=0,after=0;
    if (dst && dst!=src) memcpy(dst,src,8);
    for (size_t pos=8;pos<=n-12;) {
        size_t len=mi_png_word(src+pos);
        if (len>n-pos-12 || len>0x7fffffffU) return 0;
        const unsigned char *type=src+pos+4;
        uint32_t chunk=mi_png_word(type);
#ifdef __APPLE__
        if (crc32(0,type,(uInt)(4+len))!=mi_png_word(type+4+len)) return 0;
#endif
        int keep=1;
        switch (chunk) {
            case 0x49484452: if (pos!=8) return 0; break; // IHDR
            case 0x49444154: // IDAT
                if (after) return 0;
                pixels|=len!=0;
                break;
            case 0x49454e44: if (!pixels || len) return 0; break; // IEND
            case 0x74524e53: case 0x65584966: // tRNS, eXIf
            case 0x6163544c: case 0x6663544c: case 0x66644154: // APNG
            case 0x63494350: case 0x6d444376: case 0x634c4c69: // HDR
                return 0;
            default:
                if (!(type[0]&32)) return 0; // unknown critical chunk
                if (!known_srgb && (chunk==0x69434350 || // iCCP
                    (chunk==0x67414d41 && (len!=4 || mi_png_word(type+4)!=45455)))) return 0;
                if (pixels) after=1;
                keep=0;
        }
        if (keep) {
            if (dst && dst+out!=src+pos) memmove(dst+out,src+pos,len+12);
            out+=len+12;
            if (chunk==0x49454e44) return out;
        }
        pos+=len+12;
    }
    return 0;
}

static inline size_t mi_clip_clean_png(unsigned char *dst,const unsigned char *src,size_t n) {
    return mi_clip_clean_rgb(dst,src,n,0);
}
