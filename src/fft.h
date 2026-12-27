#pragma once
#include <bit>
#include <complex>
#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <numbers>
#include <span>
#include <vector>
#if defined(_M_X64)
#include <emmintrin.h>
namespace fft_detail {
// Two simultaneous complex products, using only baseline x64 instructions.
// The lanes of std::complex<float> are interleaved real, imaginary pairs.
inline __m128 multiply(__m128 a,__m128 b) {
    const auto re=_mm_shuffle_ps(a,a,_MM_SHUFFLE(2,2,0,0));
    const auto im=_mm_shuffle_ps(a,a,_MM_SHUFFLE(3,3,1,1));
    const auto sign=_mm_setr_ps(-0.f,0.f,-0.f,0.f);
    const auto rotated=_mm_xor_ps(sign,_mm_shuffle_ps(b,b,_MM_SHUFFLE(2,3,0,1)));
    return _mm_add_ps(_mm_mul_ps(re,b),_mm_mul_ps(im,rotated));
}
}
#endif

// Radix-two FFT. Both the spectrum analyzer and FIR partitions reuse the
// same twiddles and permutation for every block of a given size.
template<class Real>
class Fft {
    using Complex=std::complex<Real>;
    std::vector<Complex> roots_;
    std::vector<uint16_t> reverse_;
#if defined(_M_X64)
    static constexpr bool paired=std::is_same_v<Real,float>;
#else
    static constexpr bool paired=false;
#endif
public:
    explicit Fft(unsigned size) {
        if (!std::has_single_bit(size) || size>65536) throw std::invalid_argument("invalid FFT size");
        reverse_.resize(size);
        roots_.resize(paired?size:size/2);
        const Real delta=2*std::numbers::pi_v<Real>/size;
        for (unsigned i=0;i<size;++i) {
            reverse_[i]=static_cast<uint16_t>((reverse_[i/2]>>1) | ((i&1)*(size/2)));
            if (i<size/2) roots_[(paired?size/2:0)+i]=std::polar(Real(1),-delta*i);
        }
        // Put each stage's coefficients next to each other so a pair
        // can be loaded in one instruction without strided gathers.
        if constexpr (paired)
            for (unsigned half=size/4;half>=2;half/=2)
                for (unsigned j=0;j<half;++j) roots_[half+j]=roots_[2*(half+j)];
    }
    size_t size() const { return reverse_.size(); }
    unsigned reversed(unsigned index) const { return reverse_[index]; }
    void transform(std::span<Complex> data,bool inverse=false) const {
        const auto n=static_cast<unsigned>(reverse_.size());
        for (unsigned i=0;i<n;++i) {
            if (reverse_[i]>i) std::swap(data[reverse_[i]],data[i]);
            if (inverse) data[i]=std::conj(data[i]);
        }
        butterflies(data);
        if (inverse) for (auto& z:data) z=std::conj(z)/Real(n);
    }
    // Callers that already gather samples can fuse bit reversal into that copy.
    void butterflies(std::span<Complex> data) const {
        const auto n=static_cast<unsigned>(reverse_.size());
        for (unsigned i=0;i+1<n;i+=2) {
            auto& a=data[i];
            auto& b=data[i+1];
            const auto t=a-b;
            a+=b;
            b=t;
        }
        for (unsigned half=2;half<n;half*=2) {
            for (unsigned base=0;base<n;base+=2*half) {
#if defined(_M_X64)
                if constexpr (paired) {
                    for (unsigned j=0;j<half;j+=2) {
                        auto a=reinterpret_cast<float*>(&data[base+j]);
                        auto b=reinterpret_cast<float*>(&data[base+j+half]);
                        const auto root=_mm_loadu_ps(reinterpret_cast<const float*>(&roots_[half+j]));
                        const auto x=_mm_loadu_ps(a),y=fft_detail::multiply(_mm_loadu_ps(b),root);
                        _mm_storeu_ps(a,_mm_add_ps(x,y));
                        _mm_storeu_ps(b,_mm_sub_ps(x,y));
                    }
                    continue;
                }
#endif
                const unsigned stride=n/(2*half);
                for (unsigned j=0;j<half;++j) {
                    auto& a=data[base+j];
                    auto& b=data[base+j+half];
                    const auto rotated=b*roots_[j*stride];
                    b=a-rotated;
                    a+=rotated;
                }
            }
        }
    }
};
