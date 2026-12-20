#include "Fet1176Dsp.h"
#include "Fet1176Calibration.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#include <xmmintrin.h>
#endif

namespace
{
using namespace minimixer::fet1176;
constexpr double rate = 48000.0;
constexpr double pi = 3.14159265358979323846;
constexpr int block = 256;
int checks = 0, failures = 0;

void check (bool condition, const std::string& name, const std::string& detail = {})
{
    ++checks;
    if (! condition)
    {
        ++failures;
        std::printf ("FAIL %s%s%s\n", name.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    }
}

struct Buffer
{
    std::vector<float> l, r;
    const float* in[2];
    float* out[2];
    explicit Buffer (int n = block) : l (n), r (n), in { l.data(), r.data() }, out { l.data(), r.data() } {}
    void sine (int n, double hz, double amp, std::uint64_t start = 0)
    {
        for (int i = 0; i < n; ++i)
        {
            const auto p = 2.0 * 3.14159265358979323846 * hz * (start + i) / rate;
            l[i] = r[i] = static_cast<float> (amp * std::sin (p));
        }
    }
};

void process (Fet1176Dsp& dsp, Buffer& b, int n, const DspParameters& p)
{
    dsp.process (b.in, b.out, 2, n, p);
}

double steadyGr (unsigned mask = 1, float input = 7.0f, float output = 0.0f)
{
    Fet1176Dsp dsp;
    DspParameters p;
    p.input = input;
    p.outputDb = output;
    p.ratioMask = mask;
    dsp.prepare (rate, 2);
    Buffer b;
    auto sum = 0.0;
    for (int i = 0; i < 120; ++i)
    {
        b.sine (block, 1000.0, 0.35f, static_cast<std::uint64_t> (i) * block);
        process (dsp, b, block, p);
        if (i >= 100) sum += dsp.gainReductionDb();
    }
    return sum / 20.0;
}

double fundamentalAmplitude (Fet1176Dsp& dsp, const DspParameters& p,
                            double amplitude, double* rmsOut = nullptr)
{
    Buffer b;
    constexpr int warmBlocks = 375, measureBlocks = 188;
    auto sineSum = 0.0, cosineSum = 0.0, squareSum = 0.0;
    std::uint64_t measuredSample = 0;
    for (int blockIndex = 0; blockIndex < warmBlocks + measureBlocks; ++blockIndex)
    {
        b.sine (block, 1000.0, amplitude,
                static_cast<std::uint64_t> (blockIndex) * block);
        process (dsp, b, block, p);
        if (blockIndex < warmBlocks) continue;
        for (int i = 0; i < block; ++i, ++measuredSample)
        {
            const auto x = b.l[static_cast<std::size_t> (i)];
            const auto phase = 2.0 * pi * 1000.0 * measuredSample / rate;
            sineSum += x * std::sin (phase);
            cosineSum += x * std::cos (phase);
            squareSum += static_cast<double> (x) * x;
        }
    }
    constexpr auto count = measureBlocks * block;
    if (rmsOut != nullptr) *rmsOut = std::sqrt (squareSum / count);
    return 2.0 * std::sqrt (sineSum * sineSum + cosineSum * cosineSum) / count;
}

double measuredFundamentalGr (double inputPosition, unsigned ratioMask, double amplitude)
{
    DspParameters p;
    p.input = static_cast<float> (inputPosition * 10.0);
    p.outputDb = 0.75f;
    p.attackPosition = 1.0f;
    p.releasePosition = 1.0f;
    p.ratioMask = ratioMask;
    Fet1176Dsp lowDsp, highDsp;
    lowDsp.prepare (rate, 2);
    highDsp.prepare (rate, 2);
    const auto low = fundamentalAmplitude (lowDsp, p, 0.001);
    const auto high = fundamentalAmplitude (highDsp, p, amplitude);
    const auto expected = low * amplitude / 0.001;
    return 20.0 * std::log10 ((std::max) (1.0e-12, expected)
                              / (std::max) (1.0e-12, high));
}

void testNetwork()
{
    using C = RevDConstants;
    check (C::r5 == 27000.0 && C::r28 == 27000.0, "Rev D R5/R28");
    check (C::r54 == 470.0 && C::attackPot == 25000.0, "Rev D R54/R55");
    check (C::releasePot == 5000000.0 && C::r57 == 270000.0, "Rev D R56/R57");
    check (C::c27 == 0.022e-6 && C::c22 == 0.22e-6 && C::c21 == 80.0e-6,
           "Rev D C27/C22/C21");
    check (C::r52 == 47000.0 && C::r53 == 47000.0, "Rev D R52/R53");
    check (C::r21 == 56000.0 && C::r19 == 68000.0 && C::r22 == 47000.0
           && C::r78 == 56000.0, "Rev D ratio resistor ladder");
    check (C::r58 == 150.0 && C::r61 == 470.0 && C::r62 == 560.0
           && C::r63 == 1500.0 && C::r64 == 1500.0, "Rev D bias ladder");
    check (std::fabs (RevDNetwork::attackSeconds (0.0) - 0.0008) < 1.0e-9
           && RevDNetwork::attackSeconds (0.0005) > 0.00075,
           "Attack CCW remains active at the slowest time");
    check (std::fabs (RevDNetwork::attackSeconds (1.0) - 0.000020) < 1.0e-9
           && RevDNetwork::attackSeconds (0.001) > 0.00075
           && RevDNetwork::attackSeconds (0.001) <= 0.0008,
           "Attack base range 20..800 us");
    check (std::fabs (RevDNetwork::releaseSeconds (0.0) - 0.800) < 1.0e-9
           && std::fabs (RevDNetwork::releaseSeconds (1.0) - 0.045) < 1.0e-9,
           "Release effective UAD-measured range 45..800 ms");
    check (std::fabs (RevDNetwork::attackSeconds (0.5)
                      - std::sqrt (0.0008 * 0.000020)) < 1.0e-10,
           "Attack uses one continuous exponential position curve");
    check (std::fabs (RevDNetwork::releaseSeconds (0.25) - 0.670) < 1.0e-9
           && std::fabs (RevDNetwork::releaseSeconds (0.5) - 0.400) < 1.0e-9
           && std::fabs (RevDNetwork::releaseSeconds (0.75) - 0.145) < 1.0e-9
           && RevDNetwork::releaseSeconds (0.375) > 0.400
           && RevDNetwork::releaseSeconds (0.375) < 0.670,
           "Release uses continuous UAD-calibrated response anchors");

    for (const auto mask : { 1u, 2u, 4u, 8u, 15u })
    {
        auto previous = 1.0e9;
        auto monotonic = true;
        for (int i = 0; i <= 10000; ++i)
        {
            const auto position = static_cast<double> (i) / 10000.0;
            const auto effective = RevDNetwork::attackSeconds (position)
                                  * calibratedAttackScale (position, mask);
            if (effective > previous + 1.0e-15) monotonic = false;
            previous = effective;
        }
        check (monotonic, "calibrated attack RC monotonic mask " + std::to_string (mask));
    }
    constexpr double ratio4Scales[5] { 0.48, 0.88, 1.48, 1.77, 1.0 };
    constexpr double ratio12Scales[5] { 0.155, 0.34, 0.60, 0.89, 0.30 };
    for (int i = 0; i < 5; ++i)
    {
        const auto position = i * 0.25;
        check (std::fabs (calibratedAttackScale (position, 1u) - ratio4Scales[i]) < 1.0e-12
               && std::fabs (calibratedAttackScale (position, 4u) - ratio12Scales[i]) < 1.0e-12,
               "calibrated attack anchor preserved " + std::to_string (i));
    }

    RevDNetwork network;
    const auto& points = network.allPoints();
    auto distinct = 0;
    for (unsigned mask = 0; mask < 16; ++mask)
    {
        const auto& p = network.point (mask);
        check (std::isfinite (p.sidechainOhms) && p.sidechainOhms > 0.0,
               "finite sidechain mask " + std::to_string (mask));
        check (std::isfinite (p.thresholdDb) && std::isfinite (p.slope),
               "finite ratio coefficients " + std::to_string (mask));
        if (mask > 0 && mask < 15
            && std::fabs (p.slope - network.point (mask - 1).slope) > 1.0e-9)
            ++distinct;
    }
    check (distinct >= 8, "at least eight distinct network responses", std::to_string (distinct));
    check (network.point (15).slope != network.point (1).slope
           && network.point (15).slope != network.point (2).slope,
           "ALL combination differs from single buttons");
    check (std::fabs (RevDNetwork::attackSeconds (0.0) - 0.0008) < 1.0e-9,
           "attack CCW is slowest rather than OFF");
    check (RevDNetwork::attackSeconds (1.0) < RevDNetwork::attackSeconds (0.5),
           "attack CW faster");
    check (RevDNetwork::releaseSeconds (1.0) < RevDNetwork::releaseSeconds (0.0),
           "release CW faster");
    check (RevDNetwork::attackResistance (1.0) < RevDNetwork::attackResistance (0.0),
           "attack resistance monotonic");
    check (RevDNetwork::releaseResistance (1.0) < RevDNetwork::releaseResistance (0.0),
           "release resistance monotonic");
}

void testControl()
{
    const auto gr4 = steadyGr (1);
    const auto gr8 = steadyGr (2);
    const auto gr12 = steadyGr (4);
    const auto gr20 = steadyGr (8);
    const auto all = steadyGr (15);
    std::printf ("GR 4=%.3f 8=%.3f 12=%.3f 20=%.3f ALL=%.3f dB\n",
                 gr4, gr8, gr12, gr20, all);
    for (const auto input : { 0.0f, 2.5f, 5.0f, 7.5f, 10.0f })
        std::printf ("BASELINE input=%.1f gr4=%.3f gr8=%.3f\n",
                     input, steadyGr (1, input), steadyGr (2, input));
    constexpr double referenceGr[5][4] {
        { 6.246, 17.755, 25.007, 28.752 },
        { 4.942, 17.550, 25.467, 29.550 },
        { 3.934, 17.050, 25.268, 29.505 },
        { 2.563, 16.130, 24.634, 29.021 },
        { 4.073, 17.336, 25.835, 30.217 }
    };
    const unsigned masks[5] { 1, 2, 4, 8, 15 };
    auto worstError = 0.0;
    auto absoluteErrorSum = 0.0;
    for (int ratio = 0; ratio < 5; ++ratio)
    {
        int point = 0;
        for (const auto input : { 0.25, 0.5, 0.75, 1.0 })
        {
            const auto actual = measuredFundamentalGr (input, masks[ratio], 0.25);
            const auto reference = referenceGr[ratio][point];
            worstError = (std::max) (worstError, std::fabs (actual - reference));
            absoluteErrorSum += std::fabs (actual - reference);
            std::printf ("ANCHOR r%u i%d ref=%.3f actual=%.3f error=%+.3f\n",
                         masks[ratio], point, reference, actual, actual - reference);
            check (std::fabs (actual - reference) < 0.75,
                   "UAD steady GR anchor r" + std::to_string (masks[ratio])
                   + " i" + std::to_string (point),
                   std::to_string (actual - reference));
            ++point;
        }
    }
    const auto meanAbsoluteError = absoluteErrorSum / 20.0;
    std::printf ("UAD steady GR anchors=20 worst_abs_error=%.3f dB MAE=%.3f tolerance=0.750/0.500\n",
                 worstError, meanAbsoluteError);
    check (worstError <= 0.75 && meanAbsoluteError <= 0.50,
           "UAD core 20-point worst and mean GR accuracy");
    check (gr4 > 0.1 && gr8 > 0.1 && gr12 > 0.1 && gr20 > 0.1,
           "all ratio settings reduce gain");
    check (all > 0.1 && std::fabs (all - gr20) > 0.05, "ALL has distinct depth");

    Fet1176Dsp quiet, loud;
    DspParameters q, l;
    q.input = 0.0f; l.input = 10.0f; l.ratioMask = q.ratioMask = 8;
    quiet.prepare (rate, 2); loud.prepare (rate, 2);
    Buffer qb, lb;
    for (int i = 0; i < 100; ++i)
    {
        qb.sine (block, 1000, 0.35f, i * block);
        lb.sine (block, 1000, 0.35f, i * block);
        process (quiet, qb, block, q);
        process (loud, lb, block, l);
    }
    std::printf ("INPUT GR quiet=%.3f loud=%.3f\n", quiet.gainReductionDb(), loud.gainReductionDb());
    check (loud.gainReductionDb() > quiet.gainReductionDb() + 1.0, "Input drives GR");

    Fet1176Dsp lowOut, highOut;
    DspParameters lo, hi;
    lo.input = hi.input = 8.0f;
    lo.ratioMask = hi.ratioMask = 4;
    lo.outputDb = -24; hi.outputDb = 24;
    lowOut.prepare (rate, 2); highOut.prepare (rate, 2);
    Buffer lob, hib;
    auto maxDifference = 0.0;
    for (int i = 0; i < 100; ++i)
    {
        lob.sine (block, 1000, 0.35f, i * block);
        hib.sine (block, 1000, 0.35f, i * block);
        process (lowOut, lob, block, lo);
        process (highOut, hib, block, hi);
        maxDifference = (std::max) (maxDifference,
                                    static_cast<double> (std::fabs (lowOut.gainReductionDb()
                                                                    - highOut.gainReductionDb())));
    }
    std::printf ("OUTPUT max GR difference=%.8f\n", maxDifference);
    check (maxDifference < 0.001, "Output does not affect GR");
}

void testTimingAndFetMeter()
{
    auto attackTime = [] (float position)
    {
        Fet1176Dsp dsp;
        DspParameters p;
        p.input = 10; p.ratioMask = 8; p.attackPosition = position;
        dsp.prepare (rate, 2);
        float x = 0.0f, y = 0.0f;
        const float* in[2] { &x, &x };
        float* out[2] { &y, &y };
        std::vector<float> gr;
        for (int i = 0; i < 2400; ++i)
        {
            x = i < 48 ? 0.0f : 0.6f;
            dsp.process (in, out, 2, 1, p);
            if (i >= 48) gr.push_back (dsp.fetGainDb());
        }
        const auto finalGr = gr.back();
        for (std::size_t i = 0; i < gr.size(); ++i)
            if (gr[i] >= finalGr * 0.63)
                return static_cast<double> (i + 1) * 1000.0 / rate;
        return 1000.0;
    };
    const auto fast = attackTime (1.0f);
    const auto slow = attackTime (0.05f);
    std::printf ("ATTACK 63%% fast=%.3f slow=%.3f ms\n", fast, slow);
    for (const auto position : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
        std::printf ("ATTACK_POINT p=%.2f t63=%.3f ms\n", position, attackTime (position));
    check (fast > 0.005 && fast < slow * 0.7, "attack monotonic");

    auto releaseTime = [] (float position)
    {
        Fet1176Dsp dsp;
        DspParameters p;
        p.input = 10; p.ratioMask = 8; p.attackPosition = 1; p.releasePosition = position;
        dsp.prepare (rate, 2);
        float x = 0.6f, y = 0.0f;
        const float* in[2] { &x, &x };
        float* out[2] { &y, &y };
        for (int i = 0; i < 9600; ++i) dsp.process (in, out, 2, 1, p);
        const auto initial = dsp.fetGainDb();
        x = 0.0f;
        for (int i = 0; i < 192000; ++i)
        {
            dsp.process (in, out, 2, 1, p);
            if (dsp.fetGainDb() <= initial - 6.0)
                return static_cast<double> (i + 1) * 1000.0 / rate;
        }
        return 5000.0;
    };
    const auto fastRel = releaseTime (1.0f);
    const auto slowRel = releaseTime (0.0f);
    std::printf ("RELEASE -6dB fast=%.1f slow=%.1f ms (early Rds mapping; base RC=50/1100ms)\n",
                 fastRel, slowRel);
    check (fastRel > 5.0 && fastRel < slowRel, "release monotonic");

    auto fullRecovery = [&] (float position)
    {
        Fet1176Dsp d;
        DspParameters p;
        p.input = 10; p.ratioMask = 8; p.attackPosition = 1; p.releasePosition = position;
        d.prepare (rate, 2);
        std::vector<float> input (block), outputL (block), outputR (block);
        std::vector<float> zeros (block, 0.0f);
        const float* in[2] { input.data(), input.data() };
        float* out[2] { outputL.data(), outputR.data() };
        const float* quietIn[2] { zeros.data(), zeros.data() };
        for (int i = 0; i < 200; ++i)
        {
            std::fill (input.begin(), input.end(), 0.6f);
            d.process (in, out, 2, block, p);
        }
        const auto initial = d.gainReductionDb();
        for (int i = 0; i < 2400; ++i)
        {
            d.process (quietIn, out, 2, block, p);
            if (d.gainReductionDb() < initial * 0.05)
                return i * block / rate * 1000.0;
        }
        return 12800.0;
    };
    const auto completeFast = fullRecovery (1.0f);
    const auto completeSlow = fullRecovery (0.0f);
    std::printf ("RELEASE 95%% fast=%.0f slow=%.0f ms after sustained compression\n",
                 completeFast, completeSlow);
    check (completeFast < completeSlow, "full release monotonic");
    check (completeSlow > 500.0 && completeSlow < 6000.0,
           "slow sustained release remains finite and long",
           std::to_string (completeSlow));

    Fet1176Dsp dsp;
    DspParameters p;
    p.input = 9; p.ratioMask = 15; p.quality = 2;
    dsp.prepare (rate, 2);
    Buffer b;
    auto maxError = 0.0;
    for (int i = 0; i < 100; ++i)
    {
        b.sine (block, 1000, 0.4f, i * block);
        process (dsp, b, block, p);
        const auto rds = dsp.fetRdsOhms();
        const auto expected = -20.0 * std::log10 (
            (rds / (27000.0 + rds)) / (1200000.0 / (27000.0 + 1200000.0)));
        maxError = (std::max) (maxError, std::fabs (expected - dsp.fetGainDb()));
    }
    check (maxError < 0.1, "GR equals Q1 R5/Rds attenuation", std::to_string (maxError));
}

void testSharedMonoOutput()
{
    Fet1176Dsp stereo, mono;
    DspParameters p;
    p.input = 8; p.ratioMask = 8; p.quality = 1;
    stereo.prepare (rate, 2); mono.prepare (rate, 2);
    std::vector<float> l (block), r (block), outL (block), outR (block), mixed (block);
    const float* in[2] { l.data(), r.data() };
    float* stereoOut[2] { outL.data(), outR.data() };
    float* monoOut[2] { mixed.data(), mixed.data() };
    auto maxError = 0.0f;
    for (int b = 0; b < 40; ++b)
    {
        for (int i = 0; i < block; ++i)
        {
            const auto n = b * block + i;
            l[i] = static_cast<float> (0.35 * std::sin (2.0 * pi * 311.0 * n / rate));
            r[i] = static_cast<float> (0.22 * std::sin (2.0 * pi * 1733.0 * n / rate));
        }
        stereo.process (in, stereoOut, 2, block, p);
        mono.process (in, monoOut, 2, block, p);
        for (int i = 0; i < block; ++i)
            maxError = (std::max) (maxError,
                std::fabs (mixed[i] - 0.5f * (outL[i] + outR[i])));
    }
    std::printf ("MONO shared-output max error=%.9g\n", maxError);
    check (maxError < 1.0e-6f, "shared mono output averages asymmetric channel states");
}

void testDeterminism()
{
    std::vector<float> input (1024);
    for (int i = 0; i < 1024; ++i)
        input[i] = static_cast<float> (0.3 * std::sin (2.0 * pi * 777.0 * i / rate));
    Fet1176Dsp whole, chunks;
    DspParameters p;
    p.input = 8; p.ratioMask = 15; p.quality = 1;
    whole.prepare (rate, 2); chunks.prepare (rate, 2);
    auto a = input, b = input, c = input, d = input;
    std::vector<float> outA (1024), outB (1024), outC (1024), outD (1024);
    const float* inA[2] { a.data(), b.data() };
    float* outputsA[2] { outA.data(), outB.data() };
    whole.process (inA, outputsA, 2, 1024, p);
    int offset = 0;
    while (offset < 1024)
    {
        auto n = 37;
        if (offset + n > 1024) n = 1024 - offset;
        const float* inB[2] { c.data() + offset, d.data() + offset };
        float* outputsB[2] { outC.data() + offset, outD.data() + offset };
        chunks.process (inB, outputsB, 2, n, p);
        offset += n;
    }
    auto same = true;
    for (int i = 0; i < 1024; ++i)
    {
        if (outA[i] != outC[i] || outB[i] != outD[i])
        {
            if (same)
                std::printf ("DETERM first=%d A=%.9g C=%.9g B=%.9g D=%.9g\n",
                             i, outA[i], outC[i], outB[i], outD[i]);
            same = false;
        }
    }
    check (same, "block-size deterministic");
}

void testSafety()
{
    Fet1176Dsp dsp;
    DspParameters p;
    p.input = 8; p.ratioMask = 1; p.quality = 2;
    dsp.prepare (rate, 2);
    Buffer b;
    std::mt19937 rng (1176);
    auto finite = true;
    for (int blockIndex = 0; blockIndex < 500; ++blockIndex)
    {
        p.ratioMask = static_cast<unsigned> (blockIndex & 15);
        p.quality = blockIndex % 3;
        p.attackPosition = blockIndex % 7 == 0 ? 0.0f : 0.8f;
        p.releasePosition = blockIndex % 5 == 0 ? 0.0f : 0.2f;
        for (int i = 0; i < block; ++i)
        {
            const auto x = static_cast<float> (rng()) / static_cast<float> (rng.max());
            b.l[i] = x * 2.0f - 1.0f;
            b.r[i] = -b.l[i];
        }
        if (blockIndex % 13 == 0) b.l[0] = std::numeric_limits<float>::quiet_NaN();
        if (blockIndex % 17 == 0) b.r[1] = std::numeric_limits<float>::infinity();
        process (dsp, b, block, p);
        for (auto x : b.l) finite = finite && std::isfinite (x);
        for (auto x : b.r) finite = finite && std::isfinite (x);
    }
    check (finite, "random ratios and invalid inputs remain finite");

    DspParameters bypass;
    bypass.power = false;
    Buffer clean;
    clean.sine (block, 440, 0.4f);
    const auto original = clean.l;
    process (dsp, clean, block, bypass);
    check (clean.l == original, "finite bypass bit-exact");
    check (dsp.gainReductionDb() == 0.0f, "bypass resets GR");

    dsp.process (nullptr, nullptr, 2, 0, p);
    check (true, "zero samples safe");

    for (auto sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        dsp.prepare (sr, 2);
        p.quality = 2;
        p.ratioMask = 15;
        p.input = 9;
        auto ok = true;
        auto mean = 0.0;
        auto count = 0;
        const auto blocks = static_cast<int> (2.0 * sr / block);
        for (int i = 0; i < blocks; ++i)
        {
            b.sine (block, 1000, 0.4f, static_cast<std::uint64_t> (i) * block);
            dsp.process (b.in, b.out, 2, block, p);
            for (auto x : b.l)
            {
                ok = ok && std::isfinite (x) && std::fabs (x) < 8.0f;
                if (i >= blocks / 2) { mean += x; ++count; }
            }
        }
        mean /= (std::max) (1, count);
        check (ok, "sample rate stable after harmonic settling " + std::to_string (sr));
        check (std::fabs (mean) < 0.002,
               "sample rate DC after harmonic settling " + std::to_string (sr),
               std::to_string (mean));
    }
}

void testLinkAndRecovery()
{
    Fet1176Dsp linked, oneSided;
    DspParameters p;
    p.input = 9; p.ratioMask = 15; p.attackPosition = 1; p.releasePosition = 1;
    linked.prepare (rate, 2); oneSided.prepare (rate, 2);
    Buffer a, b;
    for (int i = 0; i < 150; ++i)
    {
        a.sine (block, 1000, 0.45f, i * block);
        b.sine (block, 1000, 0.45f, i * block);
        if (i > 20) std::fill (b.r.begin(), b.r.end(), 0.0f);
        process (linked, a, block, p);
        process (oneSided, b, block, p);
    }
    const auto difference = std::fabs (linked.gainReductionDb() - oneSided.gainReductionDb());
    check (difference < 0.01, "stereo max detector links GR", std::to_string (difference));

    Fet1176Dsp asymmetric;
    asymmetric.prepare (rate, 2);
    std::vector<float> asymmetricL (block), asymmetricR (block, 0.0f);
    std::vector<float> asymmetricOutL (block), asymmetricOutR (block);
    const float* asymmetricIn[2] { asymmetricL.data(), asymmetricR.data() };
    float* asymmetricOut[2] { asymmetricOutL.data(), asymmetricOutR.data() };
    auto rightPeak = 0.0;
    auto leftPeak = 0.0;
    for (int blockIndex = 0; blockIndex < 80; ++blockIndex)
    {
        for (int i = 0; i < block; ++i)
            asymmetricL[i] = static_cast<float> (0.45 * std::sin (
                2.0 * pi * 1000.0 * (blockIndex * block + i) / rate));
        asymmetric.process (asymmetricIn, asymmetricOut, 2, block, p);
        for (int i = 0; i < block; ++i)
        {
            rightPeak = (std::max) (rightPeak, static_cast<double> (std::fabs (asymmetricOutR[i])));
            leftPeak = (std::max) (leftPeak, static_cast<double> (std::fabs (asymmetricOutL[i])));
        }
    }
    std::printf ("ASYMMETRIC_COLORATION leftPeak=%.6f rightPeak=%.9g\n", leftPeak, rightPeak);
    check (rightPeak == 0.0 && leftPeak > 0.01,
           "independent channel coloration cannot inject into a silent channel",
           std::to_string (rightPeak));

    Fet1176Dsp dsp;
    dsp.prepare (rate, 2);
    p.attackPosition = 0.0f;
    Buffer off;
    for (int i = 0; i < 100; ++i)
    {
        off.sine (block, 1000, 0.6f, i * block);
        process (dsp, off, block, p);
    }
    check (dsp.gainReductionDb() > 1.0, "Attack CCW slowest setting still compresses");

    p.attackPosition = 1.0f;
    p.releasePosition = 1.0f;
    for (int i = 0; i < 100; ++i)
    {
        off.sine (block, 1000, 0.6f, i * block);
        process (dsp, off, block, p);
    }
    check (dsp.gainReductionDb() > 1.0, "Attack ON compresses");
    std::vector<float> zeroL (block, 0.0f), zeroR (block, 0.0f);
    std::vector<float> quietL (block), quietR (block);
    const float* zeroIn[2] { zeroL.data(), zeroR.data() };
    float* quietOut[2] { quietL.data(), quietR.data() };
    for (int i = 0; i < 1000; ++i)
        dsp.process (zeroIn, quietOut, 2, block, p);
    check (dsp.gainReductionDb() < 0.05, "silence releases GR to zero",
           std::to_string (dsp.gainReductionDb()));
    auto silenceSumSquares = 0.0;
    auto silenceCount = 0;
    for (int i = 0; i < 375; ++i)
    {
        dsp.process (zeroIn, quietOut, 2, block, p);
        if (i >= 187)
        {
            for (auto x : quietL)
            {
                silenceSumSquares += static_cast<double> (x) * x;
                ++silenceCount;
            }
        }
    }
    const auto silenceRms = std::sqrt (silenceSumSquares / (std::max) (1, silenceCount));
    std::printf ("SILENCE rms=%.9f detector=%.9g gr=%.6f first=%.9g last=%.9g\n",
                 silenceRms, dsp.detectorVoltage(), dsp.gainReductionDb(),
                 quietL[0], quietL[block - 1]);
    check (silenceRms < 1.0e-5, "silent input stays silent after harmonic envelope decays",
           std::to_string (silenceRms));
}

std::vector<float> captureSine (int quality, double frequency, int blocksBeforeCapture)
{
    Fet1176Dsp dsp;
    DspParameters p;
    p.input = 7; p.ratioMask = 1; p.quality = quality;
    dsp.prepare (rate, 2);
    Buffer b;
    std::vector<float> captured;
    for (int i = 0; i < blocksBeforeCapture + 16; ++i)
    {
        b.sine (block, frequency, 0.28f, static_cast<std::uint64_t> (i) * block);
        process (dsp, b, block, p);
        if (i >= blocksBeforeCapture)
            captured.insert (captured.end(), b.l.begin(), b.l.end());
    }
    return captured;
}

double amplitudeAt (const std::vector<float>& x, double hz)
{
    const auto n = x.size();
    auto re = 0.0, im = 0.0, windowSum = 0.0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto window = 0.5 - 0.5 * std::cos (2.0 * pi * i / (n - 1));
        const auto phase = 2.0 * pi * hz * i / rate;
        re += x[i] * window * std::cos (phase);
        im -= x[i] * window * std::sin (phase);
        windowSum += window;
    }
    return 2.0 * std::sqrt (re * re + im * im) / windowSum;
}

void testAudioQuality()
{
    const auto eco = captureSine (0, 13000.0, 160);
    const auto high = captureSine (2, 13000.0, 160);
    auto aliasEco = 0.0, aliasHigh = 0.0;
    for (auto hz : { 9000.0, 17000.0, 22000.0 })
    {
        aliasEco += amplitudeAt (eco, hz);
        aliasHigh += amplitudeAt (high, hz);
    }
    std::printf ("ALIAS 13kHz eco=%.6f 8x=%.6f\n", aliasEco, aliasHigh);
    check (aliasHigh < aliasEco * 0.8, "8x reduces high-frequency aliasing");

    const auto thd = captureSine (1, 1000.0, 120);
    auto fundamental = amplitudeAt (thd, 1000.0);
    auto harmonics = 0.0;
    for (int h = 2; h <= 8; ++h)
        harmonics += std::pow (amplitudeAt (thd, 1000.0 * h), 2.0);
    const auto thdPercent = 100.0 * std::sqrt (harmonics) / (fundamental > 1.0e-9 ? fundamental : 1.0);
    std::printf ("THD 1kHz 4x=%.3f%% fundamental=%.4f\n", thdPercent, fundamental);
    check (thdPercent < 15.0 && fundamental > 0.05, "THD and nominal level reasonable");

    Fet1176Dsp dsp;
    DspParameters p;
    dsp.prepare (rate, 2);
    Buffer b;
    auto sum = 0.0, sumSquares = 0.0;
    constexpr int count = 32 * block;
    for (int i = 0; i < 32; ++i)
    {
        // 低电平避免新的 Input=24 默认值触发压缩，单独验证默认增益基准。
        b.sine (block, 1000, 0.001f, i * block);
        process (dsp, b, block, p);
        for (auto x : b.l) { sum += x; sumSquares += static_cast<double> (x) * x; }
    }
    const auto mean = sum / count;
    const auto rms = std::sqrt (sumSquares / count);
    const auto predictedRms = 0.001 / std::sqrt (2.0)
        * std::pow (10.0, (panelInputGainDb (0.375) + panelOutputGainDb (0.625)) / 20.0);
    const auto levelErrorDb = 20.0 * std::log10 (rms / predictedRms);
    std::printf ("DEFAULT level rms=%.4f predicted=%.4f error=%+.3f dB dc=%.7f\n",
                 rms, predictedRms, levelErrorDb, mean);
    check (std::fabs (levelErrorDb) < 1.0,
           "default level follows measured panel gain without hidden offset");
    check (std::fabs (mean) < 0.002, "DC blocker removes offset");

    for (unsigned mask = 0; mask < 16; ++mask)
    {
        p.ratioMask = mask;
        p.input = 10;
        dsp.prepare (rate, 2);
        auto finite = true;
        for (int i = 0; i < 80; ++i)
        {
            b.sine (block, 730, 0.8f, i * block);
            process (dsp, b, block, p);
            for (auto x : b.l) finite = finite && std::isfinite (x);
        }
        check (finite && dsp.gainReductionDb() < 46.0,
               "all ratio masks process " + std::to_string (mask));
    }
}

void testInputNoiseRegression()
{
    Fet1176Dsp dsp;
    DspParameters p;
    p.input = 5.0f; p.outputDb = 0.625f; p.ratioMask = 1u;
    p.attackPosition = 0.333333f; p.releasePosition = 0.5f;
    dsp.prepare (rate, 2);
    Buffer b;
    auto jagged = 0;
    constexpr int blocks = 563;
    constexpr int settledBlock = 188;
    std::vector<float> settled;
    settled.reserve ((blocks - settledBlock) * block);
    for (int bi = 0; bi < blocks; ++bi)
    {
        for (int i = 0; i < block; ++i)
        {
            const auto index = bi * block + i;
            const auto x = 0.35 * (0.55 * std::sin (2.0 * pi * 137.0 * index / rate)
                                 + 0.30 * std::sin (2.0 * pi * 1847.0 * index / rate + 0.7)
                                 + 0.15 * std::sin (2.0 * pi * 6311.0 * index / rate + 1.4));
            b.l[i] = b.r[i] = static_cast<float> (x);
        }
        process (dsp, b, block, p);
        if (bi >= settledBlock)
            settled.insert (settled.end(), b.l.begin(), b.l.begin() + block);
    }
    for (std::size_t i = 2; i < settled.size(); ++i)
    {
        const auto d2 = settled[i] - 2.0f * settled[i - 1] + settled[i - 2];
        if (std::fabs (d2) > 0.04f) ++jagged;
    }
    std::printf ("INPUT_NOISE input=24 jagged=%d samples=%zu\n", jagged, settled.size());
    check (jagged == 0, "complex input does not trigger harmonic extrapolation spikes",
           std::to_string (jagged));

    // Input 在 48↔12 之间连续变化时，5 ms 参数平滑不应产生断裂或非有限样本。
    dsp.prepare (rate, 2);
    auto previousSweep = 0.0;
    auto maxJump = 0.0;
    auto discontinuities = 0;
    for (int bi = 0; bi < 938; ++bi)
    {
        const auto t = bi / 937.0;
        p.input = static_cast<float> (1.25 + 6.25 * (0.5 - 0.5 * std::cos (2.0 * pi * t)));
        for (int i = 0; i < block; ++i)
        {
            const auto index = bi * block + i;
            b.l[i] = b.r[i] = static_cast<float> (0.35 * std::sin (
                2.0 * pi * 1000.0 * index / rate));
        }
        process (dsp, b, block, p);
        for (int i = 0; i < block; ++i)
        {
            const auto y = static_cast<double> (b.l[i]);
            if (! std::isfinite (y)) ++discontinuities;
            const auto jump = std::fabs (y - previousSweep);
            maxJump = (std::max) (maxJump, jump);
            if (jump > 0.8) ++discontinuities;
            previousSweep = y;
        }
    }
    std::printf ("INPUT_SWEEP maxJump=%.4f discontinuities=%d\n", maxJump, discontinuities);
    check (discontinuities == 0, "continuous input sweep has no zipper discontinuity",
           std::to_string (discontinuities));
}

std::uint64_t fnv1a (const void* data, std::size_t size, std::uint64_t hash = 1469598103934665603ull)
{
    const auto* bytes = static_cast<const unsigned char*> (data);
    for (std::size_t i = 0; i < size; ++i)
    {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

std::uint64_t processFingerprint()
{
    Fet1176Dsp dsp;
    DspParameters p;
    p.input = 5; p.outputDb = 0.625f; p.ratioMask = 1u;
    p.attackPosition = 0.333333f; p.releasePosition = 0.5f; p.quality = 0;
    dsp.prepare (rate, 2);
    Buffer b;
    auto hash = 1469598103934665603ull;
    for (int bi = 0; bi < 300; ++bi)
    {
        p.input = static_cast<float> (1.25 + 6.25 * (0.5 + 0.5 * std::sin (bi * 0.031)));
        p.outputDb = static_cast<float> (0.45 + 0.30 * (0.5 + 0.5 * std::sin (bi * 0.017 + 1.0)));
        p.ratioMask = (bi / 60) % 2 == 0 ? 1u : 15u;
        p.attackPosition = static_cast<float> (0.1 + 0.8 * (0.5 + 0.5 * std::sin (bi * 0.011)));
        p.releasePosition = static_cast<float> (0.2 + 0.6 * (0.5 + 0.5 * std::sin (bi * 0.013 + 2.0)));
        for (int i = 0; i < block; ++i)
        {
            const auto index = bi * block + i;
            const auto x = 0.35 * (0.55 * std::sin (2.0 * pi * 137.0 * index / rate)
                                  + 0.30 * std::sin (2.0 * pi * 1847.0 * index / rate + 0.7)
                                  + 0.15 * std::sin (2.0 * pi * 6311.0 * index / rate + 1.4));
            b.l[i] = static_cast<float> (x);
            b.r[i] = static_cast<float> (0.8 * x + 0.1 * std::sin (2.0 * pi * 733.0 * index / rate));
        }
        process (dsp, b, block, p);
        hash = fnv1a (b.l.data(), b.l.size() * sizeof (float), hash);
        hash = fnv1a (b.r.data(), b.r.size() * sizeof (float), hash);
        const auto gr = dsp.gainReductionDb();
        hash = fnv1a (&gr, sizeof (gr), hash);
    }
    return hash;
}

void fingerprintMode()
{
    const auto hash = processFingerprint();
    std::printf ("PROCESS_FINGERPRINT=%016llx\n", static_cast<unsigned long long> (hash));
}

void testOptimizationEquivalence()
{
    const auto hash = processFingerprint();
    std::printf ("PROCESS_FINGERPRINT=%016llx\n", static_cast<unsigned long long> (hash));
    check (hash == 0x23e6d89eed1f3309ull,
           "continuous-parameter output and GR match the pre-CPU-optimization bitstream",
           std::to_string (hash));
}

void benchmark()
{
    Fet1176Dsp dsp;
    DspParameters p;
    p.input = 8; p.ratioMask = 15; p.quality = 0;
    dsp.prepare (rate, 2);
    Buffer b;
    constexpr int count = 512, warm = 32;
    std::vector<double> times;
    auto total = 0.0;
    for (int i = 0; i < warm + count; ++i)
    {
        b.sine (block, 880, 0.5f, static_cast<std::uint64_t> (i) * block);
        const auto start = std::chrono::steady_clock::now();
        process (dsp, b, block, p);
        const auto elapsed = std::chrono::duration<double, std::milli> (
            std::chrono::steady_clock::now() - start).count();
        if (i >= warm) { times.push_back (elapsed); total += elapsed; }
    }
    std::sort (times.begin(), times.end());
    const auto avg = total / count;
    const auto p99 = times[static_cast<std::size_t> (count * 0.99)];
    const auto max = times.back();
    std::printf ("BENCH avg=%.4f p99=%.4f max=%.4f budget=5.3333 ms\n", avg, p99, max);
    check (avg < 5.3333 && p99 < 5.3333 && max < 5.3333, "real-time budget");
}
}

int main (int argc, char** argv)
{
#if defined(_MSC_VER)
    const auto old = _mm_getcsr();
    _mm_setcsr (old | 0x8040);
#endif
    const auto mode = argc > 1 ? std::string (argv[1]) : std::string ("all");
    if (mode == "network") testNetwork();
    else if (mode == "control") testControl();
    else if (mode == "timing") { testTimingAndFetMeter(); testDeterminism(); testSharedMonoOutput(); }
    else if (mode == "safety") testSafety();
    else if (mode == "quality") { testLinkAndRecovery(); testAudioQuality(); }
    else if (mode == "input-noise") testInputNoiseRegression();
    else if (mode == "fingerprint") fingerprintMode();
    else if (mode == "bench") benchmark();
    else { testNetwork(); testControl(); testTimingAndFetMeter(); testDeterminism(); testSafety();
           testLinkAndRecovery(); testAudioQuality(); testInputNoiseRegression();
           testOptimizationEquivalence(); benchmark(); }
    std::printf ("DSP RESULT checks=%d failures=%d\n", checks, failures);
#if defined(_MSC_VER)
    _mm_setcsr (old);
#endif
    return failures ? 1 : 0;
}
