/* SPDX-License-Identifier: MIT */
#pragma once

#include "WaveIntf.h"
#include "WaveLoopManager.h"
#include <vector>

// A PCM filter in the existing WaveSoundBuffer chain. Each instance stays
// attached to one source and keeps the decoder's sample and label timeline.
class TVPPCMEffect : public tTJSNativeInstance, public iTVPBasicWaveFilter,
                     public tTVPSampleAndLabelSource
{
    tTVPSampleAndLabelSource *Source = nullptr;
    tTVPWaveFormat Input{};
    tTVPWaveFormat Output{};
    std::vector<tjs_uint8> SourcePCM;
    tjs_int64 LastSourceSample = 0;
    tjs_uint TailRemaining = 0;
    bool Exhausted = false;
    bool HasInput = false;

    tTVPSampleAndLabelSource *Recreate(tTVPSampleAndLabelSource *source) override;
    void Clear() override;
    void Reset() override;
    void Update() override {}
    void Decode(void *destination, tjs_uint frames, tjs_uint &written,
                tTVPWaveSegmentQueue &segments) override;

protected:
    virtual void Prepare(const tTVPWaveFormat &format) = 0;
    virtual void Process(float *samples, tjs_uint frames) = 0;
    virtual void ResetEffect() = 0;
    virtual tjs_uint OutputChannels(tjs_uint channels) const { return channels; }
    virtual tjs_uint TailMilliseconds() const { return 0; }
    const tTVPWaveFormat &GetFormat() const override { return Output; }

public:
    tjs_int64 Interface() { return reinterpret_cast<tjs_intptr_t>(static_cast<iTVPBasicWaveFilter *>(this)); }
};

// Attaches a native class to the current session's WaveSoundBuffer class.
// The function consumes the constructor's initial dispatch reference.
void TVPAttachWaveEffect(const tjs_char *name, iTJSDispatch2 *effect);
void TVPDetachWaveEffect(const tjs_char *name);
