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
