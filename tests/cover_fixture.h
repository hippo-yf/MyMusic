#pragma once
#include "cover_cache.h"
#include <stdexcept>

// 24-bit BMP with distinct colors and a non-square aspect ratio.
inline ImageBytes bitmapFixture(unsigned color,unsigned width=1024,unsigned height=512) {
    unsigned stride=(width*3+3)&~3u;
    ImageBytes pixels(54+stride*height);
    auto put=[&](unsigned at,unsigned value,int length=4) {
        for (int i=0;i<length;++i) pixels[at+i]=static_cast<unsigned char>(value>>(8*i));
    };
    put(0,0x4d42,2);put(2,static_cast<unsigned>(pixels.size()));put(10,54);put(14,40);
    put(18,width);put(22,height);put(26,1,2);put(28,24,2);put(34,height*stride);
    for (unsigned y=0;y<height;++y) for (unsigned x=0;x<width;++x) {
        unsigned pixel=54+y*stride+3*x;
        pixels[pixel]=static_cast<unsigned char>(x*255/width);
        pixels[pixel+1]=static_cast<unsigned char>(color);
        pixels[pixel+2]=static_cast<unsigned char>(y*255/height);
    }
    return pixels;
}

inline std::string coverFixture(const std::filesystem::path& file,unsigned color) {
    auto bitmap=bitmapFixture(color,128,64);
    auto key=covers::store(file,covers::thumbnail(bitmap));
    if (key.empty()) throw std::runtime_error("store test JPEG");
    return key;
}

namespace cover_fixture {
inline std::string bytes(const ImageBytes& image) {
    return {reinterpret_cast<const char*>(image.data()),image.size()};
}
inline std::string number(size_t n,int count=4,bool little=false,int bits=8) {
    std::string result(count,0);
    for (int i=0;i<count;++i,n>>=bits) result[little?i:count-1-i]=char(n&((1u<<bits)-1));
    return result;
}
inline std::string tag(const std::string& frames,int version=4) {
    return "ID3"+std::string(1,char(version))+std::string(2,0)+number(frames.size(),4,false,7)+frames;
}
inline std::string picture(const std::string& image,int role=3,int version=4,int enc=3) {
    auto data=char(enc)+(version==2?std::string("JPG"):std::string("image/jpeg\0",11))+
        char(role)+std::string(enc==1 || enc==2?2:1,0)+image;
    if (version==2) return "PIC"+number(data.size(),3)+data;
    return "APIC"+number(data.size(),4,false,version==4?7:8)+std::string(2,0)+data;
}
}
