#include "dsd_decoder.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#if defined(_M_X64)
#include <emmintrin.h>
#endif

namespace dsd {
namespace {
constexpr size_t byteTaps=16; // 128 individual DSD bits, decimate by 8
constexpr size_t halfRadius=19,finalRadius=63;

// Symmetric windowed sinc, unit gain at DC. Frequencies are cycles/input sample.
template<size_t N>
std::array<double,N> lowpass(double cutoff) {
    constexpr double pi=std::numbers::pi;
    std::array<double,N> h;
    double sum=0;
    for (size_t i=0;i<N;++i) {
        const double a=2*pi*i/(N-1);
        const double w=.35875-.48829*std::cos(a)+.14128*std::cos(2*a)-.01168*std::cos(3*a);
        const double x=pi*(double(i)-(N-1)*.5);
        h[i]=w*(x==0?2*cutoff:std::sin(2*cutoff*x)/x);
        sum+=h[i];
    }
    for (auto& v:h) v/=sum;
    return h;
}

struct Filters {
    alignas(16) float table[byteTaps/4][256][4];
    float half[halfRadius+1];
    alignas(16) float last[finalRadius+1];
    Filters() {
        const auto first=lowpass<byteTaps*8>(1./16);
        // Each entry is the contribution of eight successive +/-1 samples.
        for (size_t i=0;i<byteTaps;++i) {
            for (unsigned b=0;b<256;++b) {
                double sum=0;
                for (unsigned j=0;j<8;++j) sum+=(b&(128>>j))?first[8*i+j]:-first[8*i+j];
                table[i/4][b][i%4]=float(sum);
            }
        }
        const auto h=lowpass<2*halfRadius+1>(.25);
        for (size_t i=0;i<=halfRadius;++i) half[i]=float(h[halfRadius+i]);
        // A narrower last stage rejects ultrasonic shaped noise even when
        // the output device or a subsequent effect runs at a lower rate.
        const auto f=lowpass<2*finalRadius+1>(26000./(2*pcmRate));
        for (size_t i=0;i<=finalRadius;++i) last[i]=float(f[finalRadius+i]);
        last[0]*=.5f; // both wings include the center
    }
};

#if defined(_M_X64)
// A lookup contains four adjacent byte weights. Collect the four phases
// of the decimator together so one input byte needs 4 loads instead of 16.
struct Phases {__m128 a,b,c,d;};
inline Phases phases(const Filters& f,const uint8_t* src) {
    auto sum=[&](const uint8_t* p) {
        auto v=_mm_load_ps(f.table[0][p[0]]);
        v=_mm_add_ps(v,_mm_load_ps(f.table[1][p[4]]));
        v=_mm_add_ps(v,_mm_load_ps(f.table[2][p[8]]));
        return _mm_add_ps(v,_mm_load_ps(f.table[3][p[12]]));
    };
    Phases v{sum(src),sum(src+1),sum(src+2),sum(src+3)};
    _MM_TRANSPOSE4_PS(v.a,v.b,v.c,v.d);
    return v;
}
template<int N> inline __m128 shift(__m128 a,__m128 b) {
    const auto lo=_mm_srli_si128(_mm_castps_si128(a),4*N);
    const auto hi=_mm_slli_si128(_mm_castps_si128(b),16-4*N);
    return _mm_castsi128_ps(_mm_or_si128(lo,hi));
}
#endif

void halfBand(const Filters& f,float* x,size_t count) {
    size_t i=0;
#if defined(_M_X64)
    auto even=[](const float* p) {
        return _mm_shuffle_ps(_mm_loadu_ps(p),_mm_loadu_ps(p+4),_MM_SHUFFLE(2,0,2,0));
    };
    // Leave a scalar tail so the last pair of loads stays inside the window.
    for (;i+4<count;i+=4) {
        const auto* mid=x+2*i+halfRadius;
        auto sum=_mm_mul_ps(even(mid),_mm_set1_ps(f.half[0]));
        for (int j=1;j<=int(halfRadius);j+=2) {
            const auto pair=_mm_add_ps(even(mid-j),even(mid+j));
            sum=_mm_add_ps(sum,_mm_mul_ps(pair,_mm_set1_ps(f.half[j])));
        }
        _mm_storeu_ps(x+i,sum);
    }
#endif
    for (;i<count;++i) {
        const auto* mid=x+2*i+halfRadius;
        float sum=f.half[0]*mid[0];
        for (int j=1;j<=int(halfRadius);j+=2) sum+=f.half[j]*(mid[j]+mid[-j]);
        x[i]=sum;
    }
}

void unpack(const Filters& f,const uint8_t* data,float* x,size_t count) {
    size_t i=0;
#if defined(_M_X64)
    auto curr=phases(f,data);
    for (;i+4<count;i+=4) {
        auto next=phases(f,data+i+4);
        auto ab=_mm_add_ps(curr.a,shift<1>(curr.b,next.b));
        auto cd=_mm_add_ps(shift<2>(curr.c,next.c),shift<3>(curr.d,next.d));
        _mm_storeu_ps(x+i,_mm_add_ps(ab,cd));
        curr=next;
    }
#endif
    for (;i<count;++i) {
        float v[4]{};
        for (size_t j=0;j<byteTaps;++j) v[j%4]+=f.table[j/4][data[i+j]][j%4];
        x[i]=(v[0]+v[1])+(v[2]+v[3]);
    }
}

inline float finalSample(const Filters& f,const float* mid) {
#if defined(_M_X64)
    auto sum=_mm_setzero_ps();
    for (int j=0;j<=int(finalRadius);j+=4) {
        auto left=_mm_loadu_ps(mid-j-3);
        auto pair=_mm_add_ps(_mm_shuffle_ps(left,left,_MM_SHUFFLE(0,1,2,3)),_mm_loadu_ps(mid+j));
        sum=_mm_add_ps(sum,_mm_mul_ps(pair,_mm_load_ps(f.last+j)));
    }
    sum=_mm_add_ps(sum,_mm_movehl_ps(sum,sum));
    return _mm_cvtss_f32(_mm_add_ss(sum,_mm_shuffle_ps(sum,sum,_MM_SHUFFLE(1,1,1,1))));
#else
    float sum=0;
    for (int j=0;j<=int(finalRadius);++j) sum+=f.last[j]*(mid[j]+mid[-j]);
    return sum;
#endif
}
}

Decoder::Decoder(const std::filesystem::path& path,std::stop_token stop,const media_file::Remote& remote):source_(path,stop,remote) {
    stride_=source_.info().rate/(pcmRate*8); // 4, 8, 16
    // Back-propagate the centered filter supports to the original byte grid.
    // A seek and a sequential read therefore have identical context and phase.
    wing_=byteTaps/2+halfRadius*(stride_/2-1)+finalRadius*(stride_/2);
    const auto bits=source_.info().samples;
    frames_=std::max<uint64_t>(1,bits/(stride_*8)+(bits%(stride_*8)>=stride_*4));
    const size_t window=(batch-1)*stride_+2*wing_;
    left_.resize(window);
    right_.resize(window);
    work_.resize(window-byteTaps+1);
}

void Decoder::seek(double seconds) {
    position_=seconds>=duration()?frames_:std::min<uint64_t>(frames_,
        std::llround(std::max(0.,seconds)*pcmRate));
    next_=available_=0;
}

void Decoder::decode(std::span<const uint8_t> bytes,float* channel) {
    static const Filters f;
    size_t count=bytes.size()-byteTaps+1;
    float* x=work_.data();
    unpack(f,bytes.data(),x,count);
    // In-place half-band decimators down to 176.4 kHz. Every even
    // coefficient except the center is zero and both wings are identical.
    for (size_t step=stride_;step>2;step/=2) {
        count=(count-1)/2-halfRadius+1;
        halfBand(f,x,count);
    }
    for (size_t i=0;i<available_;++i)
        channel[2*i]=finalSample(f,x+2*i+finalRadius);
}

size_t Decoder::read(std::span<float> out,std::stop_token stop) {
    size_t written=0;
    while (written+2<=out.size() && !atEnd() && !stop.stop_requested()) {
        if (next_==available_) {
            available_=size_t(std::min<uint64_t>(batch,frames_-position_));
            next_=0;
            const size_t bytes=(available_-1)*stride_+2*wing_;
            auto left=std::span(left_).first(bytes),right=std::span(right_).first(bytes);
            source_.read(int64_t(position_*stride_)-int64_t(wing_),left,right);
            decode(left,pcm_.data());
            decode(right,pcm_.data()+1);
        }
        const auto n=std::min(available_-next_,(out.size()-written)/2);
        std::copy_n(pcm_.data()+2*next_,2*n,out.data()+written);
        written+=2*n;
        position_+=n;
        next_+=n;
    }
    return written;
}
}
