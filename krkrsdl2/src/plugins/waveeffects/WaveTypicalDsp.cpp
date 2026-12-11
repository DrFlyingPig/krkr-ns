/* SPDX-License-Identifier: MIT */
#include "tjsCommHead.h"
#include "WaveEffect.h"
#include "ncbind/ncbind.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <mutex>

#define NCB_MODULE_NAME TJS_W("wftypicaldsp.dll")

namespace
{
// The game factory uses these Butterworth presets with order 1 or 2.
// See DSPFilters, shared/DSPFilters/source/{Butterworth,PoleFilter}.cpp,
// for the original pole prototype, band edge limits and gain reference.
constexpr double Pi = 3.14159265358979323846;
constexpr double BandEdge = 1e-8;
constexpr int MaxOrder = 2;
using Complex = std::complex<double>;

enum class FilterType { LowPass, HighPass, BandPass };

struct Parameters
{
    int Order = 2;
    double Frequency = 2000;
    double Width = 1720;

    bool operator==(const Parameters &other) const
    {
        return Order == other.Order && Frequency == other.Frequency && Width == other.Width;
    }
};

struct Section
{
    double B0;
    double B1;
    double B2;
    double A1;
    double A2;
};

struct SectionState
{
    double Delay1 = 0;
    double Delay2 = 0;

    double Process(const Section &section, double input)
    {
        const double output = section.B0 * input + Delay1;
        Delay1 = section.B1 * input - section.A1 * output + Delay2;
        Delay2 = section.B2 * input - section.A2 * output;
        return output;
    }
};

Complex Bilinear(Complex pole)
{
    return (1.0 + pole) / (1.0 - pole);
}

Section MakeSection(Complex pole1, Complex pole2, double zero1, double zero2,
                    Complex reference)
{
    // Normalize via the factored response to avoid cancellation near DC.
    const double gain = std::abs((1.0 - reference * pole1) * (1.0 - reference * pole2)) /
                        std::abs((1.0 - reference * zero1) * (1.0 - reference * zero2));
    return {gain, -gain * (zero1 + zero2), gain * zero1 * zero2,
            -(pole1 + pole2).real(), (pole1 * pole2).real()};
}

class tTJSNI_WaveDSPFilter final : public TVPPCMEffect
{
    FilterType Type = FilterType::LowPass;
    std::mutex ParameterLock;
    Parameters Requested;
    Parameters Applied;
    std::array<Section, MaxOrder> Sections{};
    size_t SectionCount = 0;
    std::vector<std::array<SectionState, MaxOrder>> State;

    void BuildSections(const Parameters &params, tjs_uint rate)
    {
        const double radiansPerHz = 2 * Pi / rate;
        const double center = std::clamp(params.Frequency * radiansPerHz, BandEdge, Pi - BandEdge);
        const bool firstOrder = params.Order == 1;
        const Complex prototype = firstOrder ? Complex(-1.0) : std::polar(1.0, 3 * Pi / 4);

        SectionCount = 1;
        if (Type != FilterType::BandPass)
        {
            const bool highPass = Type == FilterType::HighPass;
            const double warped = std::tan(center / 2);
            const Complex pole = Bilinear(highPass ? warped / prototype : warped * prototype);
            const double zero = highPass ? 1.0 : -1.0;
            // Factoring in a pole and zero at zero leaves a first-order transfer unchanged.
            Sections[0] = MakeSection(pole, firstOrder ? Complex{} : std::conj(pole),
                                      zero, firstOrder ? 0.0 : zero, highPass ? -1.0 : 1.0);
        }
        else
        {
            const double halfWidth = std::max(params.Width * radiansPerHz / 2, BandEdge);
            const double lower = std::tan(std::max(center - halfWidth, BandEdge) / 2);
            const double upper = std::tan(std::min(center + halfWidth, Pi - BandEdge) / 2);
            const double centerSquared = lower * upper;
            const Complex reference = std::polar(1.0, -2 * std::atan(std::sqrt(centerSquared)));

            // Prewarped band pass maps each prototype pole to two poles.
            const Complex halfSum = prototype * ((upper - lower) / 2);
            const Complex discriminant = std::sqrt(halfSum * halfSum - centerSquared);
            // Recover the smaller root from their product at broad band widths.
            const Complex root = halfSum - discriminant;
            const Complex pole1 = Bilinear(root);
            const Complex pole2 = Bilinear(centerSquared / root);
            if (firstOrder)
                Sections[0] = MakeSection(pole1, pole2, -1, 1, reference);
            else
            {
                Sections[0] = MakeSection(pole1, std::conj(pole1), -1, 1, reference);
                Sections[1] = MakeSection(pole2, std::conj(pole2), -1, 1, reference);
                SectionCount = 2;
            }
        }
        Applied = params;
    }

    Parameters Snapshot()
    {
        const std::lock_guard<std::mutex> lock(ParameterLock);
        return Requested;
    }

protected:
    void Prepare(const tTVPWaveFormat &format) override
    {
        State.resize(format.Channels);
        BuildSections(Snapshot(), format.SamplesPerSec);
    }

    void Process(float *samples, tjs_uint frames) override
    {
        const auto params = Snapshot();
        if (!(params == Applied))
        {
            BuildSections(params, GetFormat().SamplesPerSec);
            ResetEffect();
        }
        for (tjs_uint frame = 0; frame < frames; ++frame)
        {
            for (auto &channel : State)
            {
                double sample = *samples;
                for (size_t stage = 0; stage < SectionCount; ++stage)
                    sample = channel[stage].Process(Sections[stage], sample);
                *samples++ = static_cast<float>(sample);
            }
        }
    }

    void ResetEffect() override
    {
        for (auto &channel : State) channel = {};
    }

public:
    tjs_error TJS_INTF_METHOD Construct(tjs_int count, tTJSVariant **params,
                                        iTJSDispatch2 *object) override
    {
        if (count < 2) return TJS_E_BADPARAMCOUNT;
        if (params[0]->Type() != tvtString || params[1]->Type() != tvtString ||
            ttstr(*params[1]) != TJS_W("Butterworth"))
            return TJS_E_INVALIDPARAM;

        const ttstr type(*params[0]);
        if (type == TJS_W("LowPass")) Type = FilterType::LowPass;
        else if (type == TJS_W("HighPass")) Type = FilterType::HighPass;
        else if (type == TJS_W("BandPass")) Type = FilterType::BandPass;
        else return TJS_E_INVALIDPARAM;
        return TVPPCMEffect::Construct(count, params, object);
    }

    tjs_error SetParams(tjs_int count, tTJSVariant **params)
    {
        const std::lock_guard<std::mutex> lock(ParameterLock);
        auto updated = Requested;
        const int used = Type == FilterType::BandPass ? 3 : 2;
        for (int i = 0; i < count; ++i)
        {
            // The factory always passes six slots, filling unused slots with void.
            const auto type = params[i]->Type();
            if (type == tvtVoid) continue;
            if (i >= used || (type != tvtInteger && type != tvtReal)) return TJS_E_INVALIDPARAM;

            const double value = params[i]->AsReal();
            if (!std::isfinite(value) || value <= 0) return TJS_E_INVALIDPARAM;
            if (i == 0)
            {
                if (value > MaxOrder || value != std::trunc(value)) return TJS_E_INVALIDPARAM;
                updated.Order = static_cast<int>(value);
            }
            else if (i == 1) updated.Frequency = value;
            else updated.Width = value;
        }
        Requested = updated;
        return TJS_S_OK;
    }
};

class tTJSNC_WaveDSPFilter final : public tTJSNativeClass
{
    inline static tjs_uint32 ClassID = static_cast<tjs_uint32>(-1);

    iTJSNativeInstance *CreateNativeInstance() override { return new tTJSNI_WaveDSPFilter; }

public:
    tTJSNC_WaveDSPFilter() : tTJSNativeClass(TJS_W("WaveDSPFilter"))
    {
        TJS_BEGIN_NATIVE_MEMBERS(WaveDSPFilter)
        TJS_DECL_EMPTY_FINALIZE_METHOD
        TJS_BEGIN_NATIVE_CONSTRUCTOR_DECL(instance, tTJSNI_WaveDSPFilter, WaveDSPFilter)
        {
            return TJS_S_OK;
        }
        TJS_END_NATIVE_CONSTRUCTOR_DECL(WaveDSPFilter)

        TJS_BEGIN_NATIVE_METHOD_DECL(setParams)
        {
            TJS_GET_NATIVE_INSTANCE(instance, tTJSNI_WaveDSPFilter);
            if (result) result->Clear();
            return instance->SetParams(numparams, param);
        }
        TJS_END_NATIVE_METHOD_DECL(setParams)

        TJS_BEGIN_NATIVE_PROP_DECL(interface)
        {
            TJS_BEGIN_NATIVE_PROP_GETTER
            {
                TJS_GET_NATIVE_INSTANCE(instance, tTJSNI_WaveDSPFilter);
                *result = instance->Interface();
                return TJS_S_OK;
            }
            TJS_END_NATIVE_PROP_GETTER
            TJS_DENY_NATIVE_PROP_SETTER
        }
        TJS_END_NATIVE_PROP_DECL(interface)
        TJS_END_NATIVE_MEMBERS
    }
};

void RegisterWaveDSPFilter()
{
    TVPAttachWaveEffect(TJS_W("WaveDSPFilter"), new tTJSNC_WaveDSPFilter);
}

void UnregisterWaveDSPFilter()
{
    TVPDetachWaveEffect(TJS_W("WaveDSPFilter"));
}
}

NCB_PRE_REGIST_CALLBACK(RegisterWaveDSPFilter);
NCB_POST_UNREGIST_CALLBACK(UnregisterWaveDSPFilter);

extern "C" void krkrsdl2_link_wftypicaldsp_plugin() {}
