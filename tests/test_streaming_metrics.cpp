#include "noise_processor.hpp"
#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>
#ifdef NDEBUG
#error Test assertions must be enabled
#endif
using namespace noise_toolkit;

namespace {
constexpr int fs = 48000;
constexpr int frequencies[] = {63,125,250,500,1000,2000,4000,8000,16000};

float sample(int i, int frequency, double db) {
    return static_cast<float>(20e-6 * std::sqrt(2.) * std::pow(10., db/20.)
         * std::sin(2.*std::acos(-1.) * frequency * (i%fs) / fs));
}

void check_blocks(int frequency) {
    const bool burst = frequency == 0;
    std::vector<float> x(3*fs);
    for (int i = 0; i < 3*fs; ++i) {
        const double db = burst ? (i >= 100800 && i < 105600 ? 104. : 74.) : 94.;
        x[i] = sample(i, burst ? 1000 : frequencies[frequency-1], db);
    }
    for (int n : {480,2400,4800,48000}) {
        NoiseProcessor p;
        std::vector<SecondMetrics> last(fs/n);
        for (int i = 0; i < 3*fs; i += n) {
            const auto m = p.process_segment(x.data()+i,x.data()+i+n,float(n)/fs);
            assert(m.n_samples == n);
            last[(i%fs)/n] = m;
        }
        auto a = p.aggregate_metrics(last.data(),int(last.size()),float(n)/fs);
        if (burst) {
            // 74 dB for 2.1 s, then 104 dB for 100 ms, followed by 74 dB.
            auto envelope = [](double tau) {
                double base = std::pow(10.,7.4) * (1.-std::exp(-2.1/tau));
                double decay = std::exp(-0.1/tau);
                return 10.*std::log10(base*decay + std::pow(10.,10.4)*(1.-decay));
            };
            assert(std::abs(a.LAFmax-envelope(0.125)) < 0.05);
            assert(std::abs(a.LASmax-envelope(1.)) < 0.05);
            assert(std::abs(a.LCSmax-envelope(1.)) < 0.05);
        } else {
            float levels[] = {a.freq_63hz_spl,a.freq_125hz_spl,a.freq_250hz_spl,
                a.freq_500hz_spl,a.freq_1khz_spl,a.freq_2khz_spl,a.freq_4khz_spl,
                a.freq_8khz_spl,a.freq_16khz_spl};
            assert(std::abs(levels[frequency-1]-94.) < 0.05);
            if (frequencies[frequency-1]==1000) assert(std::abs(a.LAFmax-94.)<0.05);
        }
    }
}
}

int main(int argc, char**) {
    for (int i=0;i<=9;++i) check_blocks(i);
    {
        NoiseProcessor processor;
        std::array<SecondMetrics,3> blocks{};
        for (int i=0;i<2;++i) {
            auto& m=blocks[i];
            m.duration_s=i ? 1.f : 10.f;
            m.n_samples=int(m.duration_s*fs);
            m.LAeq=m.LCeq=m.LZeq=m.freq_1khz_spl=i ? 100.f : 90.f;
        }
        const auto summary=processor.aggregate_metrics(blocks);
        assert(summary.valid_seconds==2 && summary.duration_s==11.f);
        assert(std::abs(summary.LAeq - 92.596373f)<0.001f);
        assert(summary.LAeq==summary.freq_1khz_spl && summary.LCeq==summary.LZeq);
    }
    const int seconds = argc > 1 ? 600 : 5;
    std::vector<float> x(fs);
    for(int i=0;i<fs;++i) x[i]=sample(i,63,114.);
    NoiseProcessor p;
    float worst=0;
    for(int s=0;s<seconds;++s) {
        std::array<SecondMetrics,100> blocks;
        for(int k=0;k<100;++k) {
            auto start=x.data()+480*k;
            blocks[k]=p.process_segment(start,start+480,0.01f);
        }
        const auto a=p.aggregate_metrics(blocks,0.01f);
        assert(std::isfinite(a.freq_63hz_spl));
        if (s>0) worst=std::max(worst,std::abs(a.freq_63hz_spl-114.0f));
    }
    assert(worst<0.05f);
    std::array<float,480> silence{};
    auto process=[&] { return p.process_segment(silence.data(),silence.data()+480,0.01f); };
    const auto first=process();
    assert(std::isfinite(first.freq_63hz_spl));
    SecondMetrics tail;
    for (int k=1;k<100;++k) tail=process();
    assert(tail.freq_63hz_spl < first.freq_63hz_spl - 100.0f);
    std::cout<<"seconds="<<seconds<<" worst_dB="<<worst<<" decay_10ms="
             <<first.freq_63hz_spl<<" decay_1s="<<tail.freq_63hz_spl<<'\n';
    p.reset();
    silence[200]=std::numeric_limits<float>::quiet_NaN();
    assert(process().n_samples==0);
    silence[200]=0;
    auto cold=process();
    assert(cold.freq_63hz_spl == -INFINITY && cold.LAFmax == -INFINITY);
    NoiseProcessor fresh;
    auto a=p.process_segment(x.data(),x.data()+480,0.01f);
    auto b=fresh.process_segment(x.data(),x.data()+480,0.01f);
    assert(a.freq_63hz_spl==b.freq_63hz_spl && a.LASmax==b.LASmax);
}
