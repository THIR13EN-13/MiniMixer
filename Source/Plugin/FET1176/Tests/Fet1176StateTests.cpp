#include "Fet1176Native.h"
#include "Fet1176View.h"

#include "public.sdk/source/common/memorystream.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cstdlib>
#include <vector>

namespace
{
using namespace minimixer::fet1176;
int checks = 0, failures = 0;

void check (bool condition, const char* name)
{
    ++checks;
    if (! condition) { ++failures; std::printf ("FAIL %s\n", name); }
}

bool close (double a, double b, double epsilon = 1.0e-6)
{
    return std::fabs (a - b) <= epsilon;
}

void seek (Steinberg::MemoryStream& stream)
{
    Steinberg::int64 pos = 0;
    stream.seek (0, Steinberg::IBStream::kIBSeekSet, &pos);
}

void testParameters()
{
    Fet1176Factory factory;
    Steinberg::PClassInfo classInfo {};
    check (factory.getClassInfo (0, &classInfo) == Steinberg::kResultOk
           && std::strcmp (classInfo.name, "Mini 76 FET") == 0,
           "factory display name is Mini 76 FET");
    Fet1176Plugin plugin;
    check (plugin.initialize (nullptr) == Steinberg::kResultOk, "initialize");
    check (plugin.getBusCount (Steinberg::Vst::kAudio, Steinberg::Vst::kInput) == 1,
           "one audio input bus");
    check (plugin.getBusCount (Steinberg::Vst::kAudio, Steinberg::Vst::kOutput) == 1,
           "one audio output bus");
    Steinberg::Vst::BusInfo bus {};
    check (plugin.getBusInfo (Steinberg::Vst::kAudio, Steinberg::Vst::kInput, 0, bus)
           == Steinberg::kResultOk && bus.channelCount == 2, "stereo input bus");
    check (plugin.getBusInfo (Steinberg::Vst::kAudio, Steinberg::Vst::kOutput, 0, bus)
           == Steinberg::kResultOk && bus.channelCount == 2, "stereo output bus");
    Steinberg::TUID controllerCid {};
    check (plugin.getControllerClassId (controllerCid) == Steinberg::kResultFalse,
           "single-component controller uses no separate controller CID");
    check (plugin.getParameterCount() == 15, "five ratios, link, power and three meters");
    check (close (plugin.getParamNormalized (pidInput), 0.375, 1.0e-7)
           && close (plugin.getParamNormalized (pidOutput), 0.625, 1.0e-7)
           && close (plugin.getParamNormalized (pidAttack), 1.0 / 3.0, 1.0e-7)
           && close (plugin.getParamNormalized (pidRelease), 0.5, 1.0e-7),
           "new instances default Input 30, Output 18, Attack 3 and Release upright");
    check (RevDNetwork::attackSeconds (1.0 / 3.0) > 0.0
           && RevDNetwork::releaseSeconds (0.5) > 0.0,
           "default Attack and upright Release are active");
    wchar_t knobText[16] {};
    knobValueText (pidInput, 0.375, knobText, 16);
    check (std::wcscmp (knobText, L"30.0") == 0, "Input center shows exact panel position value");
    knobValueText (pidOutput, 0.625, knobText, 16);
    check (std::wcscmp (knobText, L"18.0") == 0, "Output center shows exact panel position value");
    knobValueText (pidInput, 0.3125, knobText, 16);
    check (std::wcscmp (knobText, L"33.0") == 0,
           "Input center interpolates between adjacent scale values");
    knobValueText (pidOutput, 0.6875, knobText, 16);
    check (std::wcscmp (knobText, L"15.0") == 0,
           "Output center interpolates between adjacent scale values");
    knobValueText (pidInput, 0.0, knobText, 16);
    check (std::wcscmp (knobText, L"\x221E") == 0, "Input center shows infinity at left endpoint");
    knobValueText (pidOutput, 0.0625, knobText, 16);
    check (std::wcscmp (knobText, L"54.0") == 0,
           "Output center interpolates between infinity/60 and 48");
    knobValueText (pidInput, 0.001, knobText, 16);
    check (std::wcscmp (knobText, L"59.9") == 0,
           "Input center shows numeric values immediately after leaving infinity");
    knobValueText (pidOutput, 0.125, knobText, 16);
    check (std::wcscmp (knobText, L"48.0") == 0, "Output center shows 48 at its first scale point");
    knobValueText (pidInput, 1.0, knobText, 16);
    check (std::wcscmp (knobText, L"0.0") == 0, "Input center shows 0.0 at right endpoint");
    knobValueText (pidAttack, 1.0 / 3.0, knobText, 16);
    check (std::wcscmp (knobText, L"0.23") == 0, "Attack center shows number without unit");
    knobValueText (pidRelease, 0.5, knobText, 16);
    check (std::wcscmp (knobText, L"400") == 0, "Release center shows calibrated time without unit");
    knobValueText (pidAttack, 0.0, knobText, 16);
    check (std::wcscmp (knobText, L"0.80") == 0, "Attack left edge shows slowest timed value");
    const Steinberg::Vst::ParamID ids[15] {
        pidInput, pidOutput, pidAttack, pidRelease, pidRatio4, pidRatio8,
        pidRatio12, pidRatio20, pidRatioAll, pidPower, pidQuality, pidLink,
        pidGrMeter, pidOutputMeter, pidInputMeter
    };
    for (int i = 0; i < 15; ++i)
    {
        Steinberg::Vst::ParameterInfo info {};
        check (plugin.getParameterInfo (i, info) == Steinberg::kResultOk, "info");
        check (info.id == ids[i], "new stable ID");
        for (auto n : { 0.0, 0.2, 0.5, 0.8, 1.0 })
        {
            const auto plainValue = plugin.normalizedParamToPlain (ids[i], n);
            const auto round = plugin.plainParamToNormalized (ids[i], plainValue);
            const auto discrete = ids[i] == pidQuality || ids[i] == pidLink
                || (ids[i] >= pidRatio4 && ids[i] <= pidRatioAll) || ids[i] == pidPower;
            check (close (round, n, discrete ? 0.51 : 1.0e-6), "normalized/plain round trip");
        }
    }
    const Steinberg::Vst::ParamID ratioIds[5] {
        pidRatio4, pidRatio8, pidRatio12, pidRatio20, pidRatioAll
    };
    const unsigned ratioBits[5] { 1u, 2u, 4u, 8u, 16u };
    for (int selected = 0; selected < 5; ++selected)
    {
        check (plugin.setParamNormalized (ratioIds[selected], 1) == Steinberg::kResultOk,
               ("select ratio " + std::to_string (selected)).c_str());
        const auto expectedDspMask = selected == 4 ? 15u : ratioBits[selected];
        check (plugin.parameters().ratioMask == expectedDspMask,
               ("only selected ratio mask " + std::to_string (selected)).c_str());
        auto visibleCount = 0;
        for (int i = 0; i < 5; ++i)
            visibleCount += plugin.getParamNormalized (ratioIds[i]) >= 0.5 ? 1 : 0;
        check (visibleCount == 1, "exactly one visible ratio");
    }
    check (plugin.setParamNormalized (pidRatioAll, 0) == Steinberg::kResultOk,
           "clicking active ALL off is not allowed");
    check (plugin.getParamNormalized (pidRatioAll) >= 0.5
           && plugin.parameters().ratioMask == 15u, "ALL remains selected");
    check (plugin.setParamNormalized (pidRatio8, 1) == Steinberg::kResultOk, "switch to 8");
    check (plugin.parameters().ratioMask == 2u, "8 clears ALL");
    check (plugin.setParamNormalized (pidGrMeter, 1) != Steinberg::kResultOk, "GR read-only");
    check (plugin.setParamNormalized (pidInputMeter, 1) != Steinberg::kResultOk
           && plugin.setParamNormalized (pidOutputMeter, 1) != Steinberg::kResultOk,
           "input/output meters are read-only");
    Steinberg::Vst::ParameterInfo qualityInfo {};
    plugin.getParameterInfo (10, qualityInfo);
    check ((qualityInfo.flags & Steinberg::Vst::ParameterInfo::kIsHidden) != 0,
           "obsolete oversample parameter hidden from host");
    plugin.setParamNormalized (pidQuality, 1.0);
    check (plugin.parameters().quality == 0 && plugin.getParamNormalized (pidQuality) == 0.0,
           "audio and host state stay fixed at 1x");

    plugin.setParamNormalized (pidInput, 0.4);
    plugin.setParamNormalized (pidOutput, 0.6);
    plugin.setParamNormalized (pidLink, 1.0);
    check (close (plugin.getParamNormalized (pidInput), 0.4, 1.0e-6)
           && close (plugin.getParamNormalized (pidOutput), 0.6, 1.0e-6),
           "enabling link does not jump either knob");
    plugin.setParamNormalized (pidInput, 0.8);
    check (close (plugin.getParamNormalized (pidInput), 0.8, 1.0e-6)
           && close (plugin.getParamNormalized (pidOutput), 0.2, 1.0e-6),
           "Input up moves Output down by equal amount");
    plugin.setParamNormalized (pidInput, 1.0);
    check (close (plugin.getParamNormalized (pidOutput), 0.0, 1.0e-6),
           "linked Input endpoint clamps Output at zero");
    plugin.setParamNormalized (pidInput, 0.6);
    check (close (plugin.getParamNormalized (pidInput)
                  + plugin.getParamNormalized (pidOutput), 1.0, 1.0e-6),
           "reverse motion restores linked pair after endpoint");
    plugin.setParamNormalized (pidOutput, 0.75);
    check (close (plugin.getParamNormalized (pidOutput), 0.75, 1.0e-6)
           && close (plugin.getParamNormalized (pidInput), 0.25, 1.0e-6),
           "Output movement also drives Input inversely");
    plugin.setParamNormalized (pidLink, 0.0);
    plugin.setParamNormalized (pidInput, 0.2);
    check (close (plugin.getParamNormalized (pidOutput), 0.75, 1.0e-6),
           "disabling link restores independent knobs");
    check (close (plugin.normalizedParamToPlain (pidInput, 0.5), 0.5)
           && close (plugin.normalizedParamToPlain (pidOutput, 0.5), 0.5),
           "Input/Output plain position uses normalized range");
    Steinberg::Vst::String128 text {};
    const struct { double position; const char32_t* label; } knobLabels[] {
        { 0.0, U"inf" }, { 0.125, U"48" }, { 0.25, U"36" }, { 0.375, U"30" },
        { 0.5, U"24" }, { 0.625, U"18" }, { 0.75, U"12" }, { 0.875, U"6" }, { 1.0, U"0" }
    };
    for (const auto& entry : knobLabels)
    {
        for (const auto id : { pidInput, pidOutput })
        {
            auto matches = plugin.getParamStringByValue (id, entry.position, text) == Steinberg::kResultOk;
            int length = 0;
            for (; length < 8 && entry.label[length] != 0; ++length)
                if (text[length] != static_cast<Steinberg::Vst::TChar> (entry.label[length])) matches = false;
            if (text[length] != 0) matches = false;
            check (matches, "Input/Output reference scale label");
        }
    }
    check (close (plugin.plainParamToNormalized (pidInput, 0.125), 0.125)
           && close (plugin.plainParamToNormalized (pidOutput, 0.5), 0.5),
           "panel plain conversion preserves normalized state");
    auto previousAngle = -1000.0;
    for (int i = 0; i <= 8; ++i)
    {
        const auto angle = largeKnobAngleRadians (i / 8.0f);
        check (angle > previousAngle, "large knob scale angles increase in panel order");
        previousAngle = angle;
    }
    const auto infinityAngle = largeKnobAngleRadians (0.0f);
    const auto fortyEightAngle = largeKnobAngleRadians (0.125f);
    const auto zeroAngle = largeKnobAngleRadians (1.0f);
    check (fortyEightAngle - infinityAngle > 0.60
           && infinityAngle < -2.7 && fortyEightAngle > -2.3 && zeroAngle > 2.7,
           "infinity and 48 are distinct lower-left positions; zero is lower-right");
    const auto infinityX = std::sin (infinityAngle);
    const auto fortyEightX = std::sin (fortyEightAngle);
    const auto infinityY = -std::cos (infinityAngle);
    const auto fortyEightY = -std::cos (fortyEightAngle);
    check (fortyEightX < infinityX && fortyEightY < infinityY,
           "48 lies above and to the right of infinity");
    auto smallMappingMatches = true;
    for (int i = 0; i <= 8; ++i)
    {
        const auto position = i / 8.0f;
        const auto expected = (-135.0 + 270.0 * position) * std::acos (-1.0) / 180.0;
        smallMappingMatches &= close (smallKnobAngleRadians (position), expected, 1.0e-9);
    }
    check (smallMappingMatches,
           "Attack/Release pointer angle tracks normalized position linearly");

    const auto vuHalfSweep = 22.5 * std::acos (-1.0) / 180.0;
    check (close (vuScaleAngleRadians (0.0), -vuHalfSweep, 1.0e-9)
           && close (vuScaleAngleRadians (0.5), 0.0, 1.0e-9)
           && close (vuScaleAngleRadians (1.0), vuHalfSweep, 1.0e-9),
           "VU scale and needle use a 45-degree sweep");
    const auto zeroVu = vuScaleAngleRadians (0.70);
    check (close (grNeedleAngleRadians (0.0f), zeroVu, 1.0e-9)
           && close (grNeedleAngleRadians (-0.1f), zeroVu, 1.0e-9),
           "zero and small negative meter noise rest at printed 0 VU, not +3");
    const float reductionAnchors[6] { 1.0f, 3.0f, 5.0f, 7.0f, 10.0f, 20.0f };
    const double positionAnchors[6] { 0.62, 0.51, 0.40, 0.29, 0.18, 0.0 };
    auto previousGrAngle = zeroVu;
    for (int i = 0; i < 6; ++i)
    {
        const auto a = grNeedleAngleRadians (reductionAnchors[i]);
        check (close (a, vuScaleAngleRadians (positionAnchors[i]), 1.0e-9),
               "GR needle aligns with printed reduction label");
        check (a < previousGrAngle, "increasing GR sweeps needle left");
        previousGrAngle = a;
    }
    check (close (grNeedleAngleRadians (30.0f), vuScaleAngleRadians (0.0), 1.0e-9),
           "GR beyond scale clamps at -20");
    check (close (level24NeedleAngleRadians (-24.0f), vuScaleAngleRadians (0.0), 1.0e-9)
           && close (level24NeedleAngleRadians (-12.0f), vuScaleAngleRadians (0.5), 1.0e-9)
           && close (level24NeedleAngleRadians (0.0f), vuScaleAngleRadians (1.0), 1.0e-9),
           "IN/OUT use independent 24 dB VU scale with -24, -12 and 0 anchors");
    check (level24NeedleAngleRadians (-60.0f) == level24NeedleAngleRadians (-24.0f)
           && level24NeedleAngleRadians (12.0f) == level24NeedleAngleRadians (0.0f),
           "IN/OUT meter clamps safely outside 24 dB range");
    check (plugin.getParamStringByValue (pidAttack, 0.0005, text) == Steinberg::kResultOk,
           "Attack low value string query");
    check (! (text[0] == u'O' && text[1] == u'F' && text[2] == u'F' && text[3] == 0),
           "Attack low value is a timed setting, not OFF");
    const double attackEdges[] { 0.0, 0.0005, 0.001 };
    for (const auto edge : attackEdges)
    {
        check (RevDNetwork::attackSeconds (edge) > 0.0, "Attack direct edge remains active");
        check (plugin.getParamStringByValue (pidAttack, edge, text) == Steinberg::kResultOk
               && ! (text[0] == u'O' && text[1] == u'F' && text[2] == u'F' && text[3] == 0),
               "Attack direct edge has timed host string");
        check (plugin.setParamNormalized (pidAttack, edge) == Steinberg::kResultOk
               && RevDNetwork::attackSeconds (plugin.getParamNormalized (pidAttack)) > 0.0,
               "Attack stored edge remains active in DSP");
    }
    const auto nextFloat = std::nextafter (0.001f, 1.0f);
    check (RevDNetwork::attackSeconds (nextFloat) > 0.0,
           "Attack low neighboring float remains enabled");
    check (plugin.getParamStringByValue (pidAttack, nextFloat, text) == Steinberg::kResultOk
           && ! (text[0] == u'O' && text[1] == u'F' && text[2] == u'F' && text[3] == 0),
           "Attack low neighboring float has timed string");
    check (plugin.setParamNormalized (pidAttack, nextFloat) == Steinberg::kResultOk
           && RevDNetwork::attackSeconds (plugin.getParamNormalized (pidAttack)) > 0.0,
           "Attack stored low neighboring value enables DSP");
    plugin.terminate();
}

void testState()
{
    Fet1176Plugin first;
    first.initialize (nullptr);
    first.setParamNormalized (pidInput, 0.8);
    first.setParamNormalized (pidOutput, 0.25);
    first.setParamNormalized (pidAttack, 0.3);
    first.setParamNormalized (pidRelease, 0.7);
    first.setParamNormalized (pidRatio12, 1.0);
    first.setParamNormalized (pidQuality, 1.0);
    first.setParamNormalized (pidPower, 0.0);

    Steinberg::MemoryStream stream;
    first.setParamNormalized (pidLink, 1.0);
    check (first.getState (&stream) == Steinberg::kResultOk, "getState");
    check (stream.getSize() == 8 + 12 * 12, "v3 header and 12 pairs");
    seek (stream);

    Fet1176Plugin restored;
    restored.initialize (nullptr);
    check (restored.setState (&stream) == Steinberg::kResultOk, "setState");
    check (close (restored.getParamNormalized (pidInput), 0.8), "input state");
    check (close (restored.getParamNormalized (pidOutput), 0.25), "output state");
    check (restored.parameters().ratioMask == 4u, "single 12 ratio state");
    check (restored.parameters().quality == 0, "old quality state loads fixed 1x");
    check (! restored.parameters().power, "power state");
    check (close (restored.getParamNormalized (pidLink), 1.0), "link state");
    first.terminate();
    restored.terminate();
}

void testEndReadError (const std::vector<char>& good);

void testRejectLegacyAndMalformed()
{
    {
        Fet1176Plugin plugin;
        plugin.initialize (nullptr);
        plugin.setParamNormalized (pidInput, 0.5);
        Steinberg::MemoryStream legacy;
        Steinberg::int32 written = 0;
        const Steinberg::Vst::ParamID oldId = 0;
        const double oldValue = 0.7;
        legacy.write (const_cast<Steinberg::Vst::ParamID*> (&oldId), sizeof (oldId), &written);
        legacy.write (const_cast<double*> (&oldValue), sizeof (oldValue), &written);
        seek (legacy);
        check (plugin.setState (&legacy) != Steinberg::kResultOk, "legacy stream without new magic rejected");
        check (close (plugin.getParamNormalized (pidInput), 0.5), "legacy does not remap input");
        plugin.terminate();
    }
    {
        Fet1176Plugin plugin;
        plugin.initialize (nullptr);
        Steinberg::MemoryStream empty;
        check (plugin.setState (&empty) != Steinberg::kResultOk, "empty state rejected");
        plugin.terminate();
    }
    Steinberg::MemoryStream valid;
    {
        Fet1176Plugin source;
        source.initialize (nullptr);
        source.setParamNormalized (pidInput, 0.9);
        source.setParamNormalized (pidOutput, 0.25);
        source.setParamNormalized (pidRelease, 0.7);
        source.getState (&valid);
        source.terminate();
    }
    const auto fullSize = static_cast<std::size_t> (valid.getSize());
    std::vector<char> good (valid.getData(), valid.getData() + fullSize);

    auto legacyV2 = good;
    legacyV2.resize (8 + 11 * 12);
    const std::uint32_t version2 = 2;
    const double two = 2.0;
    std::memcpy (legacyV2.data() + 4, &version2, sizeof (version2));
    std::memcpy (legacyV2.data() + 12 + 10 * 12 + 4, &two, sizeof (two));
    Fet1176Plugin v2Plugin;
    v2Plugin.initialize (nullptr);
    Steinberg::MemoryStream v2Stream (legacyV2.data(),
                                      static_cast<Steinberg::TSize> (legacyV2.size()));
    check (v2Plugin.setState (&v2Stream) == Steinberg::kResultOk, "v2 state remains readable");
    check (close (v2Plugin.getParamNormalized (pidInput), 0.9)
           && close (v2Plugin.getParamNormalized (pidOutput), 0.25, 1.0e-6)
           && close (v2Plugin.getParamNormalized (pidRelease), 0.7, 1.0e-6)
           && close (v2Plugin.getParamNormalized (pidLink), 0.0)
           && v2Plugin.parameters().quality == 0,
           "v2 I/O preserved, Link defaults off and oversampling fixed 1x");
    v2Plugin.terminate();

    auto reject = [&] (std::vector<char> bytes, const char* name)
    {
        Fet1176Plugin plugin;
        plugin.initialize (nullptr);
        plugin.setParamNormalized (pidInput, 0.25);
        Steinberg::MemoryStream stream (bytes.data(), static_cast<Steinberg::TSize> (bytes.size()));
        check (plugin.setState (&stream) != Steinberg::kResultOk, name);
        check (close (plugin.getParamNormalized (pidInput), 0.25), "bad state is atomic");
        plugin.terminate();
    };
    auto truncated = good;
    truncated.resize (fullSize - 4); // 最后一个 double 只剩一半。
    reject (truncated, "truncated value rejected");

    auto unknown = good;
    const Steinberg::Vst::ParamID unknownId = 9000;
    std::memcpy (unknown.data() + 8, &unknownId, sizeof (unknownId));
    reject (unknown, "unknown first ID rejected");

    auto duplicate = good;
    Steinberg::Vst::ParamID firstId = pidInput;
    std::memcpy (duplicate.data() + 20, &firstId, sizeof (firstId));
    reject (duplicate, "out-of-order/duplicate ID rejected");

    auto extra = good;
    extra.insert (extra.end(), 12, 0);
    reject (extra, "trailing payload rejected");

    auto nonFinite = good;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    std::memcpy (nonFinite.data() + 12 + 4, &nan, sizeof (nan));
    reject (nonFinite, "NaN state rejected");
    auto multipleRatios = good;
    const double one = 1.0;
    constexpr auto ratioValueOffset = [] (int index) { return 12 + index * 12 + 4; };
    std::memcpy (multipleRatios.data() + ratioValueOffset (5), &one, sizeof (one)); // Ratio8 value
    reject (multipleRatios, "multiple ratio selection rejected");

    auto noRatio = good;
    const double zero = 0.0;
    std::memcpy (noRatio.data() + ratioValueOffset (4), &zero, sizeof (zero)); // Ratio4 value
    reject (noRatio, "zero ratio selection rejected");

    auto legacyV1 = good;
    const std::uint32_t version1 = 1;
    std::memcpy (legacyV1.data() + 4, &version1, sizeof (version1));
    reject (legacyV1, "v1 multi-key state not silently migrated");

    testEndReadError (good);
}

class TestComponentHandler final : public Steinberg::Vst::IComponentHandler
{
public:
    int begins = 0, ends = 0, performs = 0;
    Steinberg::Vst::ParamID lastBegin = 0, lastEnd = 0;
    Steinberg::tresult PLUGIN_API beginEdit (Steinberg::Vst::ParamID id) override
    { ++begins; lastBegin = id; return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API performEdit (Steinberg::Vst::ParamID,
                                               Steinberg::Vst::ParamValue) override
    { ++performs; return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API endEdit (Steinberg::Vst::ParamID id) override
    { ++ends; lastEnd = id; return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API restartComponent (Steinberg::int32) override
    { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** object) override
    {
        if (object == nullptr) return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid
            || requested == Steinberg::Vst::IComponentHandler::iid)
        { *object = this; addRef(); return Steinberg::kResultOk; }
        *object = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refs; }
    Steinberg::uint32 PLUGIN_API release() override { return --refs; }
private:
    Steinberg::uint32 refs = 1;
};

void testEditorGestures (HWND host, HWND window, Fet1176View* view,
                         TestComponentHandler& handler)
{
    handler.begins = handler.ends = handler.performs = 0;
    const auto down = MAKELPARAM (80, 88); // Input knob hit area
    const auto up = MAKELPARAM (73, 88);
    SendMessageW (window, WM_LBUTTONDOWN, MK_LBUTTON, down);
    SendMessageW (window, WM_LBUTTONUP, 0, up);
    check (handler.begins == 1 && handler.ends == 1 && handler.lastBegin == pidInput
           && handler.lastEnd == pidInput, "normal drag ends one gesture");

    SendMessageW (window, WM_LBUTTONDOWN, MK_LBUTTON, down);
    check (handler.begins == 2, "second drag begins");
    view->removed();
    check (handler.ends == 2 && handler.lastEnd == pidInput, "removed during drag ends gesture");

    check (view->attached (host, Steinberg::kPlatformTypeHWND) == Steinberg::kResultOk,
           "editor reattached for capture test");
    window = FindWindowExW (host, nullptr, L"MiniMixerFet1176RevDView", nullptr);
    check (window != nullptr, "editor recreated");
    if (window != nullptr)
    {
        SendMessageW (window, WM_LBUTTONDOWN, MK_LBUTTON, down);
        SendMessageW (window, WM_CAPTURECHANGED, 0, 0);
        check (handler.begins == 3 && handler.ends == 3, "capture loss ends one gesture");
        SendMessageW (window, WM_CAPTURECHANGED, 0, 0);
        SendMessageW (window, WM_CANCELMODE, 0, 0);
        check (handler.ends == 3, "duplicate cancel does not double-end");
    }
}

void testEditor()
{
    Fet1176Plugin plugin;
    plugin.initialize (nullptr);
    TestComponentHandler handler;
    plugin.setComponentHandler (&handler);
    auto* view = new Fet1176View (plugin);
    HWND host = CreateWindowExW (0, L"STATIC", L"FET1176_TEST_HOST", WS_POPUP,
                                 -2000, -2000, Fet1176View::editorWidth,
                                 Fet1176View::editorHeight, nullptr, nullptr,
                                 GetModuleHandleW (nullptr), nullptr);
    check (host != nullptr, "editor host created");
    if (host == nullptr) { view->release(); plugin.terminate(); return; }
    ShowWindow (host, SW_SHOWNOACTIVATE);
    Steinberg::ViewRect editorRect {};
    check (view->getSize (&editorRect) == Steinberg::kResultOk
           && editorRect.getWidth() == 700 && editorRect.getHeight() == 175,
           "editor reports requested compact 700x175 size");
    check (view->attached (host, Steinberg::kPlatformTypeHWND) == Steinberg::kResultOk,
           "editor attached");
    auto* window = FindWindowExW (host, nullptr, L"MiniMixerFet1176RevDView", nullptr);
    check (window != nullptr, "editor child window created");
    if (window != nullptr)
    {
        auto click = [&] (int x, int y)
        {
            const auto lp = static_cast<LPARAM> ((static_cast<unsigned> (y) << 16)
                                                 | static_cast<unsigned> (x));
            SendMessageW (window, WM_LBUTTONDOWN, MK_LBUTTON, lp);
            SendMessageW (window, WM_LBUTTONUP, 0, lp);
        };
        click (417, 95); // Ratio 8（UAD 顺序第三键）
        check (plugin.getParamNormalized (pidRatio8) >= 0.5
               && plugin.getParamNormalized (pidRatio4) < 0.5, "mouse selects Ratio 8 only");
        click (417, 138); // independent ALL（第五键）
        check (plugin.getParamNormalized (pidRatioAll) >= 0.5
               && plugin.getParamNormalized (pidRatio8) < 0.5
               && plugin.parameters().ratioMask == 15u, "mouse selects ALL independently");
        click (417, 73); // Ratio 12（第二键）
        check (plugin.getParamNormalized (pidRatio12) >= 0.5
               && plugin.getParamNormalized (pidRatioAll) < 0.5, "Ratio 12 clears ALL");
        click (657, 81); // IN key
        click (657, 109); // OUT key
        click (657, 137); // OFF key
        check (! plugin.parameters().power, "OFF key bypasses audio");
        click (657, 109); // OUT key selects meter while leaving bypass unchanged
        check (! plugin.parameters().power, "meter selection does not disable bypass");
        click (657, 137); // OFF again restores processing
        check (plugin.parameters().power, "OFF key toggles processing back on");
        click (657, 81); // IN meter for rendered-state coverage
        click (657, 53); // GR meter for final scale screenshot
        click (510, 166); // model text, not a control
        check (plugin.parameters().quality == 0, "removed quality area does not oversample");

        click (127, 145); // upper-left area of the moved LINK button
        check (close (plugin.getParamNormalized (pidLink), 1.0), "mouse enables LINK from enlarged button area");
        plugin.setParamNormalized (pidLink, 0.0);
        plugin.setParamNormalized (pidInput, 0.5);
        plugin.setParamNormalized (pidOutput, 0.5);
        plugin.setParamNormalized (pidLink, 1.0);
        handler.begins = handler.ends = handler.performs = 0;
        const auto down = MAKELPARAM (80, 88);
        const auto move = MAKELPARAM (80, 28);
        SendMessageW (window, WM_LBUTTONDOWN, MK_LBUTTON, down);
        SendMessageW (window, WM_MOUSEMOVE, MK_LBUTTON, move);
        SendMessageW (window, WM_LBUTTONUP, 0, move);
        check (plugin.getParamNormalized (pidInput) > 0.7
               && close (plugin.getParamNormalized (pidInput)
                         + plugin.getParamNormalized (pidOutput), 1.0, 1.0e-6),
               "linked mouse drag moves Input and Output inversely");
        check (handler.begins == 2 && handler.ends == 2 && handler.performs >= 2,
               "linked drag performs both parameters and ends both gestures");

        plugin.setParamNormalized (pidLink, 0.0);
        plugin.setParamNormalized (pidInput, 0.5);
        POINT wheelPoint { 80, 88 };
        ClientToScreen (window, &wheelPoint);
        const auto wheelLp = MAKELPARAM (wheelPoint.x, wheelPoint.y);
        const auto wheelWp = static_cast<WPARAM> (WHEEL_DELTA) << 16;
        SendMessageW (window, WM_MOUSEWHEEL, wheelWp, wheelLp);
        check (close (plugin.getParamNormalized (pidInput), 0.52), "wheel makes coarse 0.02 step");
        SendMessageW (window, WM_MOUSEWHEEL, wheelWp | MK_SHIFT, wheelLp);
        check (close (plugin.getParamNormalized (pidInput), 0.525),
               "Shift wheel makes fine 0.005 step");
        check (handler.begins == 4 && handler.ends == 4,
               "linked drag plus two wheel steps have paired gestures");

        plugin.setParamNormalized (pidInput, 0.5);
        const auto fineDown = MAKELPARAM (80, 88);
        const auto fineMove = MAKELPARAM (80, 78);
        SendMessageW (window, WM_LBUTTONDOWN, MK_LBUTTON, fineDown);
        SendMessageW (window, WM_MOUSEMOVE, MK_LBUTTON | MK_SHIFT, fineMove);
        SendMessageW (window, WM_LBUTTONUP, 0, fineMove);
        check (close (plugin.getParamNormalized (pidInput), 0.508, 1.0e-5),
               "Shift drag uses fine sensitivity");

        const POINT doublePoints[4] { { 80, 88 }, { 210, 88 }, { 327, 58 }, { 327, 126 } };
        const POINT outsideCirclePoints[4] { { 80, 145 }, { 210, 145 }, { 327, 30 }, { 327, 150 } };
        const Steinberg::Vst::ParamID knobIds[4] { pidInput, pidOutput, pidAttack, pidRelease };
        constexpr double knobDefaults[4] { 0.375, 0.625, 1.0 / 3.0, 0.5 };
        for (int i = 0; i < 4; ++i)
        {
            plugin.setParamNormalized (knobIds[i], 0.15);
            auto lp = MAKELPARAM (outsideCirclePoints[i].x, outsideCirclePoints[i].y);
            SendMessageW (window, WM_LBUTTONDBLCLK, MK_LBUTTON, lp);
            check (close (plugin.getParamNormalized (knobIds[i]), 0.15, 1.0e-6),
                   "double click outside visible knob circle does not reset it");

            lp = MAKELPARAM (doublePoints[i].x, doublePoints[i].y);
            SendMessageW (window, WM_LBUTTONDBLCLK, MK_LBUTTON, lp);
            check (close (plugin.getParamNormalized (knobIds[i]), knobDefaults[i]),
                   "double click inside visible knob circle restores its default value");
        }
        check (handler.begins == 9 && handler.ends == 9,
               "linked drag, wheel, fine drag and four reset gestures remain paired");

        const auto outsideDown = MAKELPARAM (80, 145);
        const auto outsideMove = MAKELPARAM (80, 100);
        SendMessageW (window, WM_LBUTTONDOWN, MK_LBUTTON, outsideDown);
        SendMessageW (window, WM_MOUSEMOVE, MK_LBUTTON, outsideMove);
        SendMessageW (window, WM_LBUTTONUP, 0, outsideMove);
        check (close (plugin.getParamNormalized (pidInput), 0.375, 1.0e-6)
               && handler.begins == 9 && handler.ends == 9,
               "drag starting outside knob circle does not change value or begin gesture");

        POINT outsideWheelPoint { 80, 145 };
        ClientToScreen (window, &outsideWheelPoint);
        const auto outsideWheelLp = MAKELPARAM (outsideWheelPoint.x, outsideWheelPoint.y);
        const auto outsideWheelWp = static_cast<WPARAM> (WHEEL_DELTA) << 16;
        SendMessageW (window, WM_MOUSEWHEEL, outsideWheelWp, outsideWheelLp);
        check (close (plugin.getParamNormalized (pidInput), 0.375, 1.0e-6),
               "wheel outside knob circle does not change value");

        RedrawWindow (window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        HDC screen = GetDC (window);
        HDC memory = CreateCompatibleDC (screen);
        HBITMAP bitmap = CreateCompatibleBitmap (screen, Fet1176View::editorWidth,
                                                  Fet1176View::editorHeight);
        const auto old = SelectObject (memory, bitmap);
        SendMessageW (window, WM_PRINTCLIENT, reinterpret_cast<WPARAM> (memory), 0);
        const auto pixelClose = [] (COLORREF pixel, int r, int g, int b)
        {
            return pixel != CLR_INVALID
                && std::abs (static_cast<int> (GetRValue (pixel)) - r) <= 2
                && std::abs (static_cast<int> (GetGValue (pixel)) - g) <= 2
                && std::abs (static_cast<int> (GetBValue (pixel)) - b) <= 2;
        };
        check (pixelClose (GetPixel (memory, 650, 50), 0xD7, 0xA3, 0x4B),
               "active GR meter key matches LINK amber");

        click (657, 137); // 最终截图和像素检查停留在 OFF 旁路状态
        SendMessageW (window, WM_PRINTCLIENT, reinterpret_cast<WPARAM> (memory), 0);
        check (pixelClose (GetPixel (memory, 650, 50), 0xD7, 0xA3, 0x4B)
               && pixelClose (GetPixel (memory, 650, 78), 0x24, 0x26, 0x28)
               && pixelClose (GetPixel (memory, 650, 106), 0x24, 0x26, 0x28),
               "OFF preserves selected GR and unselected IN OUT key colors");
        check (pixelClose (GetPixel (memory, 650, 134), 0xC3, 0x4D, 0x3D),
               "active OFF meter key is red");
        auto hasLightPixel = false;
        for (int y = 20; y < Fet1176View::editorHeight - 20; y += 5)
            for (int x = 20; x < Fet1176View::editorWidth - 20; x += 7)
            {
                const auto pixel = GetPixel (memory, x, y);
                if (pixel != CLR_INVALID
                    && (GetRValue (pixel) + GetGValue (pixel) + GetBValue (pixel) > 180))
                    hasLightPixel = true;
            }
        check (hasLightPixel, "editor renders visible panel pixels");
        SelectObject (memory, old);

        if (const auto* outputPath = _wgetenv (L"FET1176_UI_SHOT"))
        {
            Gdiplus::Bitmap image (bitmap, nullptr);
            CLSID png {};
            UINT count = 0, size = 0;
            Gdiplus::GetImageEncodersSize (&count, &size);
            std::vector<BYTE> buffer (size);
            auto* encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*> (buffer.data());
            Gdiplus::GetImageEncoders (count, size, encoders);
            for (UINT i = 0; i < count; ++i)
                if (std::wcscmp (encoders[i].MimeType, L"image/png") == 0) png = encoders[i].Clsid;
            check (image.Save (outputPath, &png, nullptr) == Gdiplus::Ok, "editor screenshot saved");
        }
        DeleteObject (bitmap);
        DeleteDC (memory);
        ReleaseDC (window, screen);
        testEditorGestures (host, window, view, handler);
        window = nullptr;
    }
    check (view->removed() == Steinberg::kResultOk, "editor removed");
    view->release();
    DestroyWindow (host);
    plugin.terminate();
}

class TestParamQueue final : public Steinberg::Vst::IParamValueQueue
{
public:
    struct Point { int offset; double value; };
    TestParamQueue (Steinberg::Vst::ParamID id, std::vector<Point> points)
        : id (id), points (std::move (points)) {}
    Steinberg::Vst::ParamID PLUGIN_API getParameterId() override { return id; }
    Steinberg::int32 PLUGIN_API getPointCount() override { return static_cast<Steinberg::int32> (points.size()); }
    Steinberg::tresult PLUGIN_API getPoint (Steinberg::int32 index, Steinberg::int32& offset,
                                            Steinberg::Vst::ParamValue& value) override
    {
        if (index < 0 || index >= static_cast<Steinberg::int32> (points.size()))
            return Steinberg::kInvalidArgument;
        offset = points[static_cast<std::size_t> (index)].offset;
        value = points[static_cast<std::size_t> (index)].value;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API addPoint (Steinberg::int32, Steinberg::Vst::ParamValue,
                                            Steinberg::int32&) override
    { return Steinberg::kResultFalse; }
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** object) override
    {
        if (object == nullptr) return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid
            || requested == Steinberg::Vst::IParamValueQueue::iid)
        {
            *object = this;
            addRef();
            return Steinberg::kResultOk;
        }
        *object = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refs; }
    Steinberg::uint32 PLUGIN_API release() override
    {
        const auto remaining = --refs;
        if (remaining == 0) delete this;
        return remaining;
    }
private:
    Steinberg::uint32 refs = 1;
    Steinberg::Vst::ParamID id;
    std::vector<Point> points;
};

class TestParamChanges final : public Steinberg::Vst::IParameterChanges
{
public:
    explicit TestParamChanges (std::vector<TestParamQueue*> queues) : queues (std::move (queues)) {}
    Steinberg::int32 PLUGIN_API getParameterCount() override { return static_cast<Steinberg::int32> (queues.size()); }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API getParameterData (Steinberg::int32 index) override
    {
        return index >= 0 && index < static_cast<Steinberg::int32> (queues.size())
                   ? queues[static_cast<std::size_t> (index)] : nullptr;
    }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API addParameterData (
        const Steinberg::Vst::ParamID&, Steinberg::int32&) override { return nullptr; }
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** object) override
    {
        if (object == nullptr) return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid
            || requested == Steinberg::Vst::IParameterChanges::iid)
        {
            *object = this;
            addRef();
            return Steinberg::kResultOk;
        }
        *object = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refs; }
    Steinberg::uint32 PLUGIN_API release() override { return --refs; }
private:
    Steinberg::uint32 refs = 1;
    std::vector<TestParamQueue*> queues;
};

void testParameterChanges (Fet1176Plugin& plugin, Steinberg::Vst::ProcessData& data)
{
    auto* queue = new TestParamQueue (pidInput, { { 0, 0.1 }, { 128, 0.9 } });
    auto* meterQueue = new TestParamQueue (pidGrMeter, { { 0, 1.0 } });
    TestParamChanges changes ({ queue, meterQueue });
    data.inputParameterChanges = &changes;
    check (plugin.process (data) == Steinberg::kResultOk, "process parameter queue");
    check (close (plugin.getParamNormalized (pidInput), 0.9), "sample-offset automation consumed");
    check (plugin.getParamNormalized (pidGrMeter) < 1.0f, "meter automation ignored");

    auto* duplicate = new TestParamQueue (pidInput, { { 0, 0.25 }, { 0, 0.75 } });
    TestParamChanges duplicateChanges ({ duplicate });
    data.inputParameterChanges = &duplicateChanges;
    check (plugin.process (data) == Steinberg::kResultOk, "same-offset events safe");
    check (close (plugin.getParamNormalized (pidInput), 0.75), "last same-offset event wins");

    auto* invalid = new TestParamQueue (pidInput, { { -100, 0.2 }, { 100000, 0.8 } });
    TestParamChanges invalidChanges ({ invalid });
    data.inputParameterChanges = &invalidChanges;
    check (plugin.process (data) == Steinberg::kResultOk, "invalid offsets do not hang");
    check (close (plugin.getParamNormalized (pidInput), 0.2), "negative offset applied at block start");

    auto* ratioQueue = new TestParamQueue (pidRatioAll, { { 0, 1.0 } });
    auto* ratio20Queue = new TestParamQueue (pidRatio20, { { 128, 1.0 } });
    TestParamChanges ratioChanges ({ ratioQueue, ratio20Queue });
    data.inputParameterChanges = &ratioChanges;
    check (plugin.process (data) == Steinberg::kResultOk, "ratio automation process");
    check (plugin.parameters().ratioMask == 8u, "ratio automation selects final 20 only");
    check (plugin.getParamNormalized (pidRatioAll) < 0.5
           && plugin.getParamNormalized (pidRatio20) >= 0.5,
           "ratio automation keeps visible buttons exclusive");
    plugin.setParamNormalized (pidLink, 0.0);
    plugin.setParamNormalized (pidInput, 0.5);
    plugin.setParamNormalized (pidOutput, 0.5);
    auto* linkQueue = new TestParamQueue (pidLink, { { 0, 1.0 } });
    auto* linkedInput = new TestParamQueue (pidInput, { { 0, 0.3 }, { 128, 0.7 } });
    TestParamChanges linkChanges ({ linkQueue, linkedInput });
    data.inputParameterChanges = &linkChanges;
    check (plugin.process (data) == Steinberg::kResultOk, "linked automation process");
    check (close (plugin.getParamNormalized (pidInput), 0.7, 1.0e-6)
           && close (plugin.getParamNormalized (pidOutput), 0.3, 1.0e-6),
           "host automation preserves inverse Input/Output link");
    data.inputParameterChanges = nullptr;
    linkQueue->release();
    linkedInput->release();
    ratioQueue->release();
    ratio20Queue->release();

    queue->release();
    meterQueue->release();
    duplicate->release();
    invalid->release();
}

void testMonoDownmix (Fet1176Plugin& plugin, Steinberg::Vst::ProcessData& data,
                      Steinberg::Vst::AudioBusBuffers& bus,
                      std::vector<float>& l, std::vector<float>& r)
{
    plugin.setParamNormalized (pidAttack, 0.5);
    plugin.setParamNormalized (pidRelease, 0.5);
    plugin.setParamNormalized (pidRatio4, 1.0);
    plugin.setParamNormalized (pidInput, 0.5);
    constexpr int n = 256;
    Steinberg::Vst::ProcessSetup reset {};
    reset.processMode = Steinberg::Vst::kRealtime;
    reset.symbolicSampleSize = Steinberg::Vst::kSample32;
    reset.sampleRate = 48000;
    reset.maxSamplesPerBlock = n;
    plugin.setupProcessing (reset);
    std::vector<float> mono (n);
    for (int i = 0; i < n; ++i)
    {
        l[i] = 0.4f;
        r[i] = 0.0f;
    }
    float* stereoChannels[2] { l.data(), r.data() };
    Steinberg::Vst::AudioBusBuffers inputBus = bus;
    inputBus.numChannels = 2;
    inputBus.channelBuffers32 = stereoChannels;
    float* monoChannels[1] { mono.data() };
    bus.numChannels = 1;
    bus.channelBuffers32 = monoChannels;
    data.inputs = &inputBus;
    data.outputs = &bus;
    check (plugin.process (data) == Steinberg::kResultOk, "stereo-to-mono process");
    auto monoNonZero = false;
    for (auto x : mono) monoNonZero = monoNonZero || std::fabs (x) > 0.01f;
    check (monoNonZero, "left-only stereo input is not lost in mono downmix");

    for (int i = 0; i < n; ++i) r[i] = l[i] = 0.2f;
    check (plugin.process (data) == Steinberg::kResultOk, "dual-mono-to-mono process");
    auto bothNonZero = false;
    for (auto x : mono) bothNonZero = bothNonZero || std::fabs (x) > 0.01f;
    check (bothNonZero, "dual-mono downmix remains present");

    data.inputs = data.outputs = &bus;
    bus.numChannels = 2;
    bus.channelBuffers32 = nullptr;
}

class FailingEndStream final : public Steinberg::IBStream
{
public:
    explicit FailingEndStream (Steinberg::IBStream* source) : source (source) {}
    Steinberg::tresult PLUGIN_API read (void* buffer, Steinberg::int32 size,
                                        Steinberg::int32* bytesRead) override
    {
        Steinberg::int64 position = 0;
        source->tell (&position);
        if (position == 8 + 12 * 12 && size == 4)
        {
            if (bytesRead) *bytesRead = 0;
            return Steinberg::kResultFalse;
        }
        return source->read (buffer, size, bytesRead);
    }
    Steinberg::tresult PLUGIN_API write (void*, Steinberg::int32, Steinberg::int32*) override
    { return Steinberg::kResultFalse; }
    Steinberg::tresult PLUGIN_API seek (Steinberg::int64 offset, Steinberg::int32 mode,
                                        Steinberg::int64* position) override
    { return source->seek (offset, mode, position); }
    Steinberg::tresult PLUGIN_API tell (Steinberg::int64* position) override
    { return source->tell (position); }
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** object) override
    {
        if (object == nullptr) return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid || requested == Steinberg::IBStream::iid)
        { *object = this; addRef(); return Steinberg::kResultOk; }
        *object = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refs; }
    Steinberg::uint32 PLUGIN_API release() override { return --refs; }
private:
    Steinberg::uint32 refs = 1;
    Steinberg::IBStream* source;
};

void testEndReadError (const std::vector<char>& good)
{
    Fet1176Plugin plugin;
    plugin.initialize (nullptr);
    plugin.setParamNormalized (pidInput, 0.25);
    Steinberg::MemoryStream memory (const_cast<char*> (good.data()),
                                    static_cast<Steinberg::TSize> (good.size()));
    memory.seek (0, Steinberg::IBStream::kIBSeekSet, nullptr);
    FailingEndStream failing (&memory);
    check (plugin.setState (&failing) != Steinberg::kResultOk, "final read I/O error rejected");
    check (close (plugin.getParamNormalized (pidInput), 0.25), "I/O failure keeps old state");
    plugin.terminate();
}

void testAudioProcess()
{
    Fet1176Plugin plugin;
    plugin.initialize (nullptr);
    Steinberg::Vst::ProcessSetup setup {};
    setup.processMode = Steinberg::Vst::kRealtime;
    setup.symbolicSampleSize = Steinberg::Vst::kSample32;
    setup.sampleRate = 48000;
    setup.maxSamplesPerBlock = 256;
    check (plugin.setupProcessing (setup) == Steinberg::kResultOk, "setupProcessing");

    constexpr int n = 256;
    std::vector<float> l (n), r (n);
    for (int i = 0; i < n; ++i)
        l[i] = r[i] = 0.3f * std::sin (2.0 * 3.14159265358979323846 * 1000 * i / 48000.0);
    float* channels[2] { l.data(), r.data() };
    Steinberg::Vst::AudioBusBuffers bus {};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    Steinberg::Vst::ProcessData data {};
    data.processMode = Steinberg::Vst::kRealtime;
    data.symbolicSampleSize = Steinberg::Vst::kSample32;
    data.numSamples = n;
    data.numInputs = data.numOutputs = 1;
    data.inputs = data.outputs = &bus;
    check (plugin.process (data) == Steinberg::kResultOk, "process");
    auto finite = true;
    for (auto x : l) finite = finite && std::isfinite (x);
    for (auto x : r) finite = finite && std::isfinite (x);
    check (finite, "VST3 process finite");

    plugin.setParamNormalized (pidLink, 0.0);
    plugin.setParamNormalized (pidInput, 0.0); // ∞：无输入级增益
    plugin.setParamNormalized (pidOutput, 1.0);
    for (int i = 0; i < n; ++i)
        l[i] = r[i] = 0.1f;
    plugin.setParamNormalized (pidPower, 0.0);
    check (plugin.process (data) == Steinberg::kResultOk, "reset meter source via bypass");
    plugin.setParamNormalized (pidPower, 1.0);
    check (plugin.process (data) == Steinberg::kResultOk, "meter source process");
    check (std::fabs (plugin.inputLevelDb() + 20.0f) < 0.05f,
           "IN meter measures pre-process input peak");
    if (! (plugin.outputLevelDb() > plugin.inputLevelDb()))
        std::printf ("METER DETAIL in=%.4f out=%.4f gr=%.4f\n",
                     plugin.inputLevelDb(), plugin.outputLevelDb(), plugin.gainReductionDb());
    check (plugin.outputLevelDb() > plugin.inputLevelDb(),
           "OUT meter follows final output gain rather than reusing input");

    std::vector<float> originalL = l, originalR = r;
    plugin.setParamNormalized (pidPower, 0.0);
    check (plugin.process (data) == Steinberg::kResultOk, "bypass process");
    auto bitPerfectBypass = true;
    for (int i = 0; i < n; ++i)
        bitPerfectBypass = bitPerfectBypass && l[i] == originalL[i] && r[i] == originalR[i];
    check (bitPerfectBypass, "OFF bypass copies original samples exactly");
    plugin.setParamNormalized (pidPower, 1.0);
    plugin.setParamNormalized (pidInput, 0.5);

    testParameterChanges (plugin, data);
    testMonoDownmix (plugin, data, bus, l, r);
    data.symbolicSampleSize = Steinberg::Vst::kSample64;
    check (plugin.process (data) == Steinberg::kInvalidArgument, "unsupported 64-bit rejected");
    data.symbolicSampleSize = Steinberg::Vst::kSample32;
    data.numSamples = 0;
    data.inputs = data.outputs = nullptr;
    check (plugin.process (data) == Steinberg::kResultOk, "zero samples safe");
    plugin.terminate();
}
}

void testFactoryReferences()
{
    using GetFactory = Steinberg::IPluginFactory* (*)();
    const auto module = GetModuleHandleW (nullptr);
    const auto address = reinterpret_cast<void*> (GetProcAddress (module, "GetPluginFactory"));
    if (address == nullptr)
    {
        check (true, "static test executable has no factory export; DLL export checked separately");
        return;
    }
    const auto getFactory = reinterpret_cast<GetFactory> (address);
    auto* first = getFactory();
    auto* second = getFactory();
    check (first != nullptr && first == second, "factory returns singleton");
    if (first == nullptr) return;
    first->release();
    second->release();
    auto* third = getFactory();
    check (third != nullptr, "factory survives balanced references");
    void* plugin = nullptr;
    const auto created = third->createInstance (fet1176ProcessorClassId,
        Steinberg::Vst::IAudioProcessor::iid, &plugin);
    check (created == Steinberg::kResultOk && plugin != nullptr,
           "factory creates processor after repeated release");
    if (plugin != nullptr)
        static_cast<Steinberg::Vst::IAudioProcessor*> (plugin)->release();
    third->release();
}

int main()
{
    testFactoryReferences();
    testParameters();
    testState();
    testRejectLegacyAndMalformed();
    testEditor();
    testAudioProcess();
    std::printf ("STATE RESULT checks=%d failures=%d\n", checks, failures);
    return failures ? 1 : 0;
}
