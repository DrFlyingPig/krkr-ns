/* SPDX-License-Identifier: MIT */
#include "tjsCommHead.h"
#include "WaveEffect.h"
#include "MsgIntf.h"
#include "ScriptMgnIntf.h"
#include <algorithm>
#include <map>
#include <memory>
#include <limits>

tTVPSampleAndLabelSource *TVPPCMEffect::Recreate(tTVPSampleAndLabelSource *source)
{
    if (Source) TVPThrowExceptionMessage(TVPCannotConnectMultipleWaveSoundBufferAtOnce);
    const auto format = source->GetFormat();
    if (!format.Channels || format.Channels > 32 || !format.SamplesPerSec ||
        !format.BytesPerSample || format.BytesPerSample > 4 ||
        !format.BitsPerSample || format.BitsPerSample > format.BytesPerSample * 8 ||
        (format.IsFloat && (format.BitsPerSample != 32 || format.BytesPerSample != sizeof(float))))
        TVPThrowExceptionMessage(TJS_W("Unsupported PCM format for wave filter"));
    Prepare(format);
    Input = Output = format;
    Output.IsFloat = true;
    Output.BitsPerSample = 32;
    Output.BytesPerSample = sizeof(float);
    Output.Channels = OutputChannels(Input.Channels);
    if (Output.Channels != Input.Channels) Output.SpeakerConfig = 0;
    Reset();
    Source = source;
    return this;
}

void TVPPCMEffect::Clear()
{
    Source = nullptr;
    Reset();
    std::vector<tjs_uint8>().swap(SourcePCM);
}

void TVPPCMEffect::Reset()
{
    LastSourceSample = 0;
    TailRemaining = 0;
    Exhausted = false;
    HasInput = false;
    ResetEffect();
}

void TVPPCMEffect::Decode(void *destination, tjs_uint frames, tjs_uint &written,
                          tTVPWaveSegmentQueue &segments)
{
    written = 0;
    if (!Source || !frames) return;
    auto *samples = static_cast<float *>(destination);
    if (!Exhausted)
    {
        if (Input.IsFloat)
            Source->Decode(samples, frames, written, segments);
        else
        {
            SourcePCM.resize(static_cast<size_t>(frames) * Input.Channels * Input.BytesPerSample);
            Source->Decode(SourcePCM.data(), frames, written, segments);
            TVPConvertPCMToFloat(samples, SourcePCM.data(), Input, written);
        }
        if (written)
        {
            if (Input.Channels == 1 && Output.Channels == 2)
            {
                for (size_t i = written; i > 0; --i)
                {
                    const float mono = samples[i - 1];
                    samples[2 * i - 2] = samples[2 * i - 1] = mono;
                }
            }
            HasInput = true;
            if (!segments.GetSegments().empty())
            {
                const auto &segment = segments.GetSegments().back();
                LastSourceSample = segment.Start + segment.Length;
            }
        }
        if (written < frames)
        {
            Exhausted = true;
            if (HasInput)
                TailRemaining = static_cast<tjs_uint>(std::min<tjs_uint64>(
                    static_cast<tjs_uint64>(TailMilliseconds()) * Input.SamplesPerSec / 1000,
                    std::numeric_limits<tjs_uint>::max()));
        }
    }
    const auto tail = std::min(frames - written, TailRemaining);
    if (tail)
    {
        std::fill_n(samples + static_cast<size_t>(written) * Output.Channels,
                    static_cast<size_t>(tail) * Output.Channels, 0.0f);
        // The filter generates PCM here. There is no additional decoder audio
        // or label position to advance through while the effect decays.
        segments.Enqueue(tTVPWaveSegment(LastSourceSample, 0, tail));
        written += tail;
        TailRemaining -= tail;
    }
    if (written) Process(samples, written);
}

namespace
{
using DispatchRef = std::unique_ptr<iTJSDispatch2, void (*)(iTJSDispatch2 *)>;
std::map<tjs_string, tTJSVariant> InstalledEffects;

void Release(iTJSDispatch2 *object) { if (object) object->Release(); }

tTJSVariant WaveClass()
{
    DispatchRef global(TVPGetScriptDispatch(), Release);
    tTJSVariant value;
    if (global)
        global->PropGet(TJS_IGNOREPROP, TJS_W("WaveSoundBuffer"), nullptr, &value, global.get());
    return value;
}
}

void TVPAttachWaveEffect(const tjs_char *name, iTJSDispatch2 *effect)
{
    DispatchRef owned(effect, Release);
    auto wave = WaveClass();
    if (wave.Type() != tvtObject) return;
    auto *klass = wave.AsObjectNoAddRef();
    if (!klass) return;
    tTJSVariant existing;
    if (TJS_SUCCEEDED(klass->PropGet(TJS_IGNOREPROP, name, nullptr, &existing, klass))) return;

    const tTJSVariant value(effect, effect);
    const auto inserted = InstalledEffects.try_emplace(name, value);
    if (!inserted.second) return;
    try
    {
        if (TJS_SUCCEEDED(klass->PropSet(TJS_MEMBERENSURE | TJS_STATICMEMBER | TJS_IGNOREPROP,
                                        name, nullptr, &value, klass)))
            return;
    }
    catch (...)
    {
        InstalledEffects.erase(inserted.first);
        throw;
    }
    InstalledEffects.erase(inserted.first);
}

void TVPDetachWaveEffect(const tjs_char *name)
{
    const auto entry = InstalledEffects.find(name);
    if (entry == InstalledEffects.end()) return;
    const auto installed = entry->second;
    InstalledEffects.erase(entry);
    auto wave = WaveClass();
    if (wave.Type() != tvtObject) return;
    auto *klass = wave.AsObjectNoAddRef();
    tTJSVariant existing;
    if (klass && TJS_SUCCEEDED(klass->PropGet(TJS_IGNOREPROP, name, nullptr, &existing, klass)) &&
        existing.Type() == tvtObject && existing.AsObjectNoAddRef() == installed.AsObjectNoAddRef())
        klass->DeleteMember(0, name, nullptr, klass);
}
