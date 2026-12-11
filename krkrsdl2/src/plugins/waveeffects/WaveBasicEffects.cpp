/* SPDX-License-Identifier: MIT */
#include "tjsCommHead.h"
#include "WaveEffect.h"
#include "ncbind/ncbind.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>

#define NCB_MODULE_NAME TJS_W("wfbasiceffect.dll")

namespace
{
tjs_uint Milliseconds(double value)
{
    return static_cast<tjs_uint>(std::clamp(value, 0.0,
        static_cast<double>(std::numeric_limits<tjs_uint>::max())));
}

struct DelayLine
{
    std::vector<float> Values;
    size_t Position = 0;

    float Read() const { return Values[Position]; }

    void Push(float sample)
    {
        Values[Position] = sample;
        if (++Position == Values.size()) Position = 0;
    }

    void Reset()
    {
        std::fill(Values.begin(), Values.end(), 0.0f);
        Position = 0;
    }
};

// STK FreeVerb's delay tuning and mix law. Delay storage is per instance,
// including when several voices play with different sample rates.
class Reverb final : public TVPPCMEffect
{
    struct Comb
    {
        DelayLine Delay;
        float LowPass = 0;
    };

    struct Channel
    {
        std::array<Comb, 8> Combs;
        std::array<DelayLine, 4> AllPasses;

        float Tick(float input, float feedback, float pole)
        {
            float sum = 0.0f;
            for (auto &comb : Combs)
            {
                const float low = pole * comb.LowPass + (1.0f - pole) * comb.Delay.Read();
                comb.LowPass = std::abs(low) < 1.0e-20f ? 0.0f : low;
                const float next = input + feedback * comb.LowPass;
                comb.Delay.Push(next);
                sum += next;
            }
            for (auto &delay : AllPasses)
            {
                const float previous = delay.Read();
                delay.Push(sum + previous * 0.5f);
                sum = previous - sum;
            }
            return sum;
        }
    };

    std::array<std::atomic<double>, 6> Settings{{0.75, 0.75, 0.25, 1.0, 0.0, 1000.0}};
    std::array<Channel, 2> Channels;
    bool MonoInput = false;

    void Prepare(const tTVPWaveFormat &format) override
    {
        if (format.Channels != 1 && format.Channels != 2)
            TVPThrowExceptionMessage(TJS_W("StkFreeVerb requires mono or stereo PCM"));
        MonoInput = format.Channels == 1;
        constexpr std::array combLengths{1617, 1557, 1491, 1422, 1356, 1277, 1188, 1116};
        constexpr std::array allPassLengths{225, 556, 441, 341};
        const auto delayLength = [rate = format.SamplesPerSec](int length, size_t channel) {
            return std::max<size_t>(1, static_cast<tjs_uint64>(length) * rate / 44100) + channel * 23;
        };
        for (size_t channel = 0; channel < Channels.size(); ++channel)
        {
            auto &state = Channels[channel];
            for (size_t i = 0; i < combLengths.size(); ++i)
                state.Combs[i].Delay.Values.resize(delayLength(combLengths[i], channel));
            for (size_t i = 0; i < allPassLengths.size(); ++i)
                state.AllPasses[i].Values.resize(delayLength(allPassLengths[i], channel));
        }
    }

    void ResetEffect() override
    {
        for (auto &channel : Channels)
        {
            for (auto &comb : channel.Combs)
            {
                comb.Delay.Reset();
                comb.LowPass = 0.0f;
            }
            for (auto &delay : channel.AllPasses) delay.Reset();
        }
    }

    void Process(float *samples, tjs_uint frames) override
    {
        const float mix = Get(0);
        const float room = Get(1);
        const float damping = Get(2);
        const float width = Get(3);
        const bool frozen = Get(4) != 0;
        const float dry = 2.0f * (1.0f - mix) / (2.0f + mix);
        const float wet = 1.0f - dry;
        const float direct = wet * (1.0f + width) * 0.5f;
        const float opposite = wet * (1.0f - width) * 0.5f;
        const float feedback = frozen ? 1.0f : 0.7f + 0.28f * room;
        const float pole = frozen ? 0.0f : 0.4f * damping;
        const float drive = frozen ? 0.0f : MonoInput ? 0.0075f : 0.015f;
        for (; frames; --frames, samples += 2)
        {
            const float input = (samples[0] + samples[1]) * drive;
            const float left = Channels[0].Tick(input, feedback, pole);
            const float right = Channels[1].Tick(input, feedback, pole);
            samples[0] = dry * samples[0] + direct * left + opposite * right;
            samples[1] = dry * samples[1] + direct * right + opposite * left;
        }
    }

    tjs_uint OutputChannels(tjs_uint) const override { return 2; }
    tjs_uint TailMilliseconds() const override { return Milliseconds(Get(5)); }

public:
    double Get(size_t index) const { return Settings[index].load(std::memory_order_relaxed); }

    tjs_error Set(size_t index, const tTJSVariant &parameter)
    {
        const double value = static_cast<tjs_real>(parameter);
        if (!std::isfinite(value)) return TJS_E_INVALIDPARAM;
        const double normalized = index == 5 ? Milliseconds(value) :
            index == 4 ? (value != 0.0) : std::clamp(value, 0.0, 1.0);
        Settings[index].store(normalized, std::memory_order_relaxed);
        return TJS_S_OK;
    }

    tjs_error Configure(tjs_int count, tTJSVariant **params)
    {
        for (tjs_int i = 0; i < std::min<tjs_int>(count, Settings.size()); ++i)
        {
            if (params[i]->Type() == tvtVoid) continue;
            const auto status = Set(i, *params[i]);
            if (TJS_FAILED(status)) return status;
        }
        return TJS_S_OK;
    }
};

class Delay final : public TVPPCMEffect
{
    mutable std::mutex Mutex;
    DelayLine Line;
    tjs_uint Rate = 0;
    tjs_uint Channels = 0;
    tjs_uint Time = 0;
    tjs_uint Extend = 0;
    float Feedback = 0;
    float Mix = 0;

    static void ConfigureLine(DelayLine &line, tjs_uint rate, tjs_uint channels, tjs_uint time)
    {
        const auto frames = static_cast<tjs_uint64>(time) * rate / 1000;
        if (frames > line.Values.max_size() / channels)
            TVPThrowExceptionMessage(TJS_W("DelayEffect time is too large"));
        line.Values.assign(static_cast<size_t>(frames) * channels, 0.0f);
        line.Position = 0;
    }

    void Prepare(const tTVPWaveFormat &format) override
    {
        std::lock_guard<std::mutex> lock(Mutex);
        ConfigureLine(Line, format.SamplesPerSec, format.Channels, Time);
        Rate = format.SamplesPerSec;
        Channels = format.Channels;
    }

    void ResetEffect() override
    {
        std::lock_guard<std::mutex> lock(Mutex);
        Line.Reset();
    }

    void Process(float *samples, tjs_uint frames) override
    {
        std::lock_guard<std::mutex> lock(Mutex);
        if (Line.Values.empty()) return;
        const float dry = 1.0f - Mix;
        for (size_t i = 0; i < static_cast<size_t>(frames) * Channels; ++i)
        {
            const float echo = Line.Read();
            Line.Push(samples[i] + echo * Feedback);
            samples[i] = dry * samples[i] + Mix * echo;
        }
    }

    tjs_uint TailMilliseconds() const override
    {
        std::lock_guard<std::mutex> lock(Mutex);
        return Extend;
    }

public:
    tjs_error Configure(tjs_int count, tTJSVariant **params)
    {
        if (count < 3) return TJS_E_BADPARAMCOUNT;
        const double time = static_cast<tjs_real>(*params[0]);
        const double feedback = static_cast<tjs_real>(*params[1]);
        const double mix = static_cast<tjs_real>(*params[2]);
        const double extend = count > 3 && params[3]->Type() != tvtVoid ?
            static_cast<tjs_real>(*params[3]) : time;
        if (!std::isfinite(time) || !std::isfinite(feedback) ||
            !std::isfinite(mix) || !std::isfinite(extend)) return TJS_E_INVALIDPARAM;

        std::lock_guard<std::mutex> lock(Mutex);
        if (Rate) ConfigureLine(Line, Rate, Channels, Milliseconds(time));
        Time = Milliseconds(time);
        Extend = Milliseconds(extend);
        Feedback = std::clamp(feedback, 0.0, 1.0);
        Mix = std::clamp(mix, 0.0, 1.0);
        return TJS_S_OK;
    }
};

#define TVP_WAVE_FILTER_INTERFACE(Instance) \
    TJS_BEGIN_NATIVE_PROP_DECL(interface) { \
        TJS_BEGIN_NATIVE_PROP_GETTER { \
            TJS_GET_NATIVE_INSTANCE(filter, Instance); \
            *result = filter->Interface(); \
            return TJS_S_OK; \
        } TJS_END_NATIVE_PROP_GETTER \
        TJS_DENY_NATIVE_PROP_SETTER \
    } TJS_END_NATIVE_PROP_DECL(interface)

#define TVP_REVERB_PROPERTY(name, index) \
    TJS_BEGIN_NATIVE_PROP_DECL(name) { \
        TJS_BEGIN_NATIVE_PROP_GETTER { \
            TJS_GET_NATIVE_INSTANCE(filter, Reverb); \
            *result = filter->Get(index); \
            return TJS_S_OK; \
        } TJS_END_NATIVE_PROP_GETTER \
        TJS_BEGIN_NATIVE_PROP_SETTER { \
            TJS_GET_NATIVE_INSTANCE(filter, Reverb); \
            return filter->Set(index, *param); \
        } TJS_END_NATIVE_PROP_SETTER \
    } TJS_END_NATIVE_PROP_DECL(name)

class ReverbClass final : public tTJSNativeClass
{
    static tjs_uint32 ClassID;
    iTJSNativeInstance *CreateNativeInstance() override { return new Reverb; }

public:
    ReverbClass() : tTJSNativeClass(TJS_W("StkFreeVerb"))
    {
        TJS_BEGIN_NATIVE_MEMBERS(StkFreeVerb)
        TJS_DECL_EMPTY_FINALIZE_METHOD
        TJS_BEGIN_NATIVE_CONSTRUCTOR_DECL(filter, Reverb, StkFreeVerb)
        {
            return filter->Configure(numparams, param);
        }
        TJS_END_NATIVE_CONSTRUCTOR_DECL(StkFreeVerb)
        TVP_WAVE_FILTER_INTERFACE(Reverb)
        TVP_REVERB_PROPERTY(effectMix, 0)
        TVP_REVERB_PROPERTY(roomSize, 1)
        TVP_REVERB_PROPERTY(damping, 2)
        TVP_REVERB_PROPERTY(width, 3)
        TVP_REVERB_PROPERTY(mode, 4)
        TVP_REVERB_PROPERTY(extend, 5)
        TJS_END_NATIVE_MEMBERS
    }
};

class DelayClass final : public tTJSNativeClass
{
    static tjs_uint32 ClassID;
    iTJSNativeInstance *CreateNativeInstance() override { return new Delay; }

public:
    DelayClass() : tTJSNativeClass(TJS_W("DelayEffect"))
    {
        TJS_BEGIN_NATIVE_MEMBERS(DelayEffect)
        TJS_DECL_EMPTY_FINALIZE_METHOD
        TJS_BEGIN_NATIVE_CONSTRUCTOR_DECL(filter, Delay, DelayEffect)
        {
            return numparams ? filter->Configure(numparams, param) : TJS_S_OK;
        }
        TJS_END_NATIVE_CONSTRUCTOR_DECL(DelayEffect)
        TVP_WAVE_FILTER_INTERFACE(Delay)
        TJS_BEGIN_NATIVE_METHOD_DECL(init)
        {
            TJS_GET_NATIVE_INSTANCE(filter, Delay);
            if (result) result->Clear();
            return filter->Configure(numparams, param);
        }
        TJS_END_NATIVE_METHOD_DECL(init)
        TJS_END_NATIVE_MEMBERS
    }
};

tjs_uint32 ReverbClass::ClassID = static_cast<tjs_uint32>(-1);
tjs_uint32 DelayClass::ClassID = static_cast<tjs_uint32>(-1);

void RegisterBasicEffects()
{
    TVPAttachWaveEffect(TJS_W("StkFreeVerb"), new ReverbClass());
    TVPAttachWaveEffect(TJS_W("DelayEffect"), new DelayClass());
}

void UnregisterBasicEffects()
{
    TVPDetachWaveEffect(TJS_W("DelayEffect"));
    TVPDetachWaveEffect(TJS_W("StkFreeVerb"));
}
}

NCB_PRE_REGIST_CALLBACK(RegisterBasicEffects);
NCB_PRE_UNREGIST_CALLBACK(UnregisterBasicEffects);

extern "C" void krkrsdl2_link_wfbasiceffect_plugin() {}
