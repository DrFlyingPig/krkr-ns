// Switch implementation of the text descriptor and track controls used by
// LimeLight's MultiTrackMusicSupport. Decoding and loop/label handling still
// use the engine's ordinary audio pipeline.
#include "tjsCommHead.h"

#include "CharacterSet.h"
#include "DebugIntf.h"
#include "MsgIntf.h"
#include "ScriptMgnIntf.h"
#include "StorageIntf.h"
#include "WaveIntf.h"
#include "WuMultiTrack.h"
#include "ncbind/ncbind.hpp"
#include "tjsArray.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#define NCB_MODULE_NAME TJS_W("wumultitrack.dll")

namespace
{
struct Track
{
	tjs_string Name;
	std::vector<unsigned> Channels;
	float Gain = 1.0f;
	float Target = 1.0f;
	float Step = 0.0f;
	tjs_uint64 RampRemaining = 0;
};

struct Descriptor
{
	tjs_string Source;
	unsigned Channels = 0;
	std::vector<Track> Tracks;
};

struct GainChange
{
	tjs_string Name;
	bool All = false;
	float Gain = 0.0f;
};

struct DelayedChange
{
	std::vector<tjs_uint64> Positions;
	std::vector<GainChange> Gains;
	tjs_uint64 Duration;
};

bool ParseUnsigned(const std::string &text, unsigned &value)
{
	const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
	return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool ReadDescriptor(const ttstr &placed, Descriptor &result)
{
	std::unique_ptr<tTJSBinaryStream> stream(TVPCreateStream(placed, TJS_BS_READ));
	if(!stream) return false;
	const auto size = stream->GetSize();
	if(!size || size > 64 * 1024) return false;
	std::string text(static_cast<size_t>(size), '\0');
	stream->ReadBuffer(text.data(), static_cast<tjs_uint>(size));
	if(text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);

	std::vector<tjs_string> mutes;
	std::istringstream lines(text);
	std::string line;
	while(std::getline(lines, line))
	{
		std::istringstream fields(line);
		std::string command, argument, extra;
		if(!(fields >> command) || command.front() == '#') continue;
		if(!(fields >> argument)) return false;
		if(command == "channel")
		{
			if(result.Channels || !ParseUnsigned(argument, result.Channels) ||
				result.Channels == 0 || result.Channels > 2 || fields >> extra) return false;
			continue;
		}

		tjs_string name;
		if(!TVPUtf8ToUtf16(name, argument) || name.empty()) return false;
		if(command == "source")
		{
			if(!result.Source.empty() || fields >> extra) return false;
			result.Source = std::move(name);
		}
		else if(command == "track")
		{
			if(std::any_of(result.Tracks.begin(), result.Tracks.end(),
				[&](const Track &track) { return track.Name == name; })) return false;
			Track track;
			track.Name = std::move(name);
			while(fields >> extra)
			{
				unsigned channel;
				if(track.Channels.size() >= 2 || !ParseUnsigned(extra, channel)) return false;
				track.Channels.push_back(channel);
			}
			result.Tracks.push_back(std::move(track));
		}
		else if(command == "mute")
		{
			if(fields >> extra) return false;
			mutes.push_back(std::move(name));
		}
		else return false;
	}

	if(result.Source.empty() || !result.Channels || result.Tracks.empty()) return false;
	for(const auto &track : result.Tracks)
		if(track.Channels.size() != result.Channels) return false;
	for(const auto &name : mutes)
	{
		const auto track = std::find_if(result.Tracks.begin(), result.Tracks.end(),
			[&](const Track &entry) { return entry.Name == name; });
		if(track == result.Tracks.end()) return false;
		track->Gain = track->Target = 0.0f;
	}
	return true;
}
}

class tTVPWuMultiTrackState
{
public:
	const ttstr ID;
	const unsigned SampleRate;
	std::vector<Track> Tracks;
	std::vector<DelayedChange> Delayed;
	std::mutex Mutex;

	tTVPWuMultiTrackState(const ttstr &id, unsigned sampleRate, std::vector<Track> tracks)
		: ID(id), SampleRate(sampleRate), Tracks(std::move(tracks)) {}

	Track *Find(const tjs_string &name)
	{
		const auto track = std::find_if(Tracks.begin(), Tracks.end(),
			[&](const Track &entry) { return entry.Name == name; });
		return track != Tracks.end() ? &*track : nullptr;
	}

	void Apply(Track &track, float gain, tjs_uint64 duration)
	{
		track.Target = gain;
		track.RampRemaining = duration;
		if(duration) track.Step = (gain - track.Gain) / static_cast<float>(duration);
		else track.Gain = gain;
	}

	bool Accepts(const GainChange &change)
	{
		return change.All || Find(change.Name);
	}

	void Apply(const GainChange &change, tjs_uint64 duration)
	{
		if(change.All)
		{
			for(auto &track : Tracks) Apply(track, change.Gain, duration);
		}
		else if(auto *track = Find(change.Name)) Apply(*track, change.Gain, duration);
	}
};

namespace
{
// TJS controls are resolved by open ID on the script thread. The
// decoder owns each state; expired registry entries never keep a song alive.
std::map<tjs_string, std::weak_ptr<tTVPWuMultiTrackState>> OpenTracks;
tjs_uint64 NextOpenID = 0;
tTJSVariant RegisteredWaveClass;
tTJSVariant RegisteredCallbacks;

class MultiTrackDecoder final : public tTVPWaveDecoder
{
	std::unique_ptr<tTVPWaveDecoder> Source;
	tTVPWaveFormat Input{};
	tTVPWaveFormat Output{};
	tjs_uint64 Position = 0;
	std::vector<tjs_uint8> PCM;
	std::vector<float> Samples;
	const bool MixedSource;

public:
	const std::shared_ptr<tTVPWuMultiTrackState> State;

	MultiTrackDecoder(std::unique_ptr<tTVPWaveDecoder> source, tTVPWaveFormat input,
		unsigned channels, std::shared_ptr<tTVPWuMultiTrackState> state)
		: Source(std::move(source)), Input(input), Output(input), MixedSource(state->ID.IsEmpty()),
		  State(std::move(state))
	{
		if(MixedSource) return;
		Output.Channels = channels;
		Output.SpeakerConfig = 0;
		Output.IsFloat = true;
		Output.BitsPerSample = 32;
		Output.BytesPerSample = sizeof(float);
	}

	void GetFormat(tTVPWaveFormat &format) override
	{
		if(MixedSource) Source->GetFormat(format);
		else format = Output;
	}

	bool DesiredFormat(const tTVPWaveFormat &format) override
	{
		return MixedSource && Source->DesiredFormat(format);
	}

	bool SetPosition(tjs_uint64 position) override
	{
		if(!Source->SetPosition(position)) return false;
		Position = position;
		return true;
	}

	bool Render(void *buffer, tjs_uint requested, tjs_uint &rendered) override
	{
		if(MixedSource) return Source->Render(buffer, requested, rendered);
		rendered = 0;
		if(!requested) return true;
		const auto values = static_cast<size_t>(requested) * Input.Channels;
		PCM.resize(values * Input.BytesPerSample);
		const bool more = Source->Render(PCM.data(), requested, rendered);
		if(!rendered) return more;
		Samples.resize(static_cast<size_t>(rendered) * Input.Channels);
		TVPConvertPCMToFloat(Samples.data(), PCM.data(), Input, rendered);

		auto *output = static_cast<float *>(buffer);
		std::lock_guard<std::mutex> lock(State->Mutex);
		tjs_uint frame = 0;
		while(frame < rendered)
		{
			tjs_uint nextFrame = rendered;
			auto &delayed = State->Delayed;
			for(auto it = delayed.begin(); it != delayed.end(); )
			{
				const auto position = std::lower_bound(it->Positions.begin(), it->Positions.end(), Position + frame);
				if(position == it->Positions.end() || *position != Position + frame)
				{
					if(position != it->Positions.end() && *position < Position + nextFrame)
						nextFrame = static_cast<tjs_uint>(*position - Position);
					++it;
					continue;
				}
				for(const auto &change : it->Gains)
					State->Apply(change, it->Duration);
				it = delayed.erase(it);
			}

			for(; frame < nextFrame; ++frame)
			{
				float mix[2]{};
				const auto *input = Samples.data() + static_cast<size_t>(frame) * Input.Channels;
				for(auto &track : State->Tracks)
				{
					if(track.RampRemaining)
					{
						track.Gain += track.Step;
						if(!--track.RampRemaining) track.Gain = track.Target;
					}
					for(unsigned channel = 0; channel < Output.Channels; ++channel)
						mix[channel] += input[track.Channels[channel]] * track.Gain;
				}
				for(unsigned channel = 0; channel < Output.Channels; ++channel)
					*output++ = std::clamp(mix[channel], -1.0f, 1.0f);
			}
		}
		Position += rendered;
		return more;
	}
};

class MultiTrackCreator final : public tTVPWaveDecoderCreator
{
public:
	tTVPWaveDecoder *Create(const ttstr &storage, const ttstr &extension) override
	{
		if(extension != TJS_W(".mchx")) return nullptr;
		const ttstr placed = TVPGetPlacedPath(storage);
		Descriptor descriptor;
		if(placed.IsEmpty() || !ReadDescriptor(placed, descriptor))
			TVPThrowExceptionMessage(TJS_W("Invalid multitrack audio descriptor: %1"), storage);

		const ttstr sourceName(descriptor.Source);
		ttstr sourceExtension = TVPExtractStorageExt(sourceName);
		sourceExtension.ToLowerCase();
		if(sourceExtension == TJS_W(".mchx") || sourceExtension == TJS_W(".mtrk"))
			TVPThrowExceptionMessage(TJS_W("Invalid multitrack audio source: %1"), sourceName);
		const ttstr relative = TVPExtractStoragePath(placed) + sourceName;
		const ttstr source = TVPIsExistentStorage(relative) ? relative : sourceName;
		std::unique_ptr<tTVPWaveDecoder> decoder(TVPCreateWaveDecoder(source));
		if(!decoder) return nullptr;
		tTVPWaveFormat format{};
		decoder->GetFormat(format);
		const bool separate = std::all_of(descriptor.Tracks.begin(), descriptor.Tracks.end(),
			[&](const Track &track)
			{
				return std::all_of(track.Channels.begin(), track.Channels.end(),
					[&](unsigned channel) { return channel < format.Channels; });
			});
		if(!separate && format.Channels != descriptor.Channels)
			TVPThrowExceptionMessage(TJS_W("Multitrack audio channel layout does not match: %1"), source);

		ttstr id;
		if(separate) id = ttstr(to_tjs_string(static_cast<unsigned long long>(++NextOpenID)));
		else
		{
			// Some repacks keep the descriptor and loop labels but replace
			// the linked source with a stereo mix. Keep that mix intact.
			TVPAddLog(ttstr(TJS_W("[audio] multitrack descriptor uses a mixed source: ")) + placed);
			descriptor.Tracks.clear();
		}

		auto state = std::make_shared<tTVPWuMultiTrackState>(id, format.SamplesPerSec,
			std::move(descriptor.Tracks));
		return new MultiTrackDecoder(std::move(decoder), format, descriptor.Channels, std::move(state));
	}
} Creator;

using DispatchPtr = std::unique_ptr<iTJSDispatch2, void (*)(iTJSDispatch2 *)>;

DispatchPtr OwnDispatch(iTJSDispatch2 *object)
{
	return {object, [](iTJSDispatch2 *value) { if(value) value->Release(); }};
}

tTJSVariant WaveClass()
{
	auto global = OwnDispatch(TVPGetScriptDispatch());
	tTJSVariant result;
	if(global) global->PropGet(0, TJS_W("WaveSoundBuffer"), nullptr, &result, global.get());
	return result;
}

tTJSArrayNI *ArrayInstance(const tTJSVariant &value)
{
	if(value.Type() != tvtObject) return nullptr;
	auto *array = value.AsObjectNoAddRef();
	iTJSNativeInstance *instance = nullptr;
	if(!array || TJS_FAILED(array->NativeInstanceSupport(TJS_NIS_GETINSTANCE,
		TJSGetArrayClassID(), &instance))) return nullptr;
	return static_cast<tTJSArrayNI *>(instance);
}

std::shared_ptr<tTVPWuMultiTrackState> FindState(const tTJSVariant &id)
{
	if(id.Type() != tvtString) return {};
	const ttstr name(id);
	const auto it = OpenTracks.find(name.AsStdString());
	return it != OpenTracks.end() ? it->second.lock() : nullptr;
}

bool ReadDuration(const tTVPWuMultiTrackState &state, const tTJSVariant &arg,
	tjs_uint64 &duration)
{
	if(arg.Type() == tvtVoid) { duration = 0; return true; }
	if(arg.Type() != tvtInteger) return false;
	const auto milliseconds = static_cast<tjs_int64>(arg);
	if(milliseconds < 0 || !state.SampleRate || static_cast<tjs_uint64>(milliseconds) >
		std::numeric_limits<tjs_uint64>::max() / state.SampleRate) return false;
	duration = static_cast<tjs_uint64>(milliseconds) * state.SampleRate / 1000;
	return true;
}

bool ReadGain(const tTJSVariant &name, const tTJSVariant &gain, GainChange &change)
{
	if((name.Type() != tvtString && name.Type() != tvtVoid) ||
		(gain.Type() != tvtInteger && gain.Type() != tvtReal))
		return false;
	change.All = name.Type() == tvtVoid;
	if(!change.All) change.Name = ttstr(name).AsStdString();
	const double value = static_cast<tjs_real>(gain);
	if(!(value >= 0 && value <= 1)) return false;
	change.Gain = static_cast<float>(value);
	return true;
}

tjs_error SetMask(tTJSVariant *result, tjs_int count, tTJSVariant **parameters, iTJSDispatch2 *)
{
	if(count < 3) return TJS_E_BADPARAMCOUNT;
	auto state = FindState(*parameters[0]);
	if(!state) return TJS_E_INVALIDPARAM;
	tjs_uint64 duration = 0;
	GainChange change{};
	if(!ReadGain(*parameters[1], *parameters[2], change) ||
		(count >= 4 && !ReadDuration(*state, *parameters[3], duration)))
		return TJS_E_INVALIDPARAM;
	std::lock_guard<std::mutex> lock(state->Mutex);
	if(!state->Accepts(change)) return TJS_E_INVALIDPARAM;
	state->Apply(change, duration);
	if(result) result->Clear();
	return TJS_S_OK;
}

tjs_error SetDelayedMask(tTJSVariant *result, tjs_int count, tTJSVariant **parameters, iTJSDispatch2 *)
{
	if(count < 3) return TJS_E_BADPARAMCOUNT;
	auto state = FindState(*parameters[0]);
	auto *positions = ArrayInstance(*parameters[1]);
	auto *pairs = ArrayInstance(*parameters[2]);
	if(!state || !positions || !pairs || positions->Items.empty() ||
		pairs->Items.empty() || pairs->Items.size() % 2)
		return TJS_E_INVALIDPARAM;
	DelayedChange change{};
	if(count >= 4 && !ReadDuration(*state, *parameters[3], change.Duration))
		return TJS_E_INVALIDPARAM;
	for(const auto &position : positions->Items)
	{
		if(position.Type() != tvtInteger || static_cast<tjs_int64>(position) < 0)
			return TJS_E_INVALIDPARAM;
		change.Positions.push_back(static_cast<tjs_uint64>(static_cast<tjs_int64>(position)));
	}
	std::sort(change.Positions.begin(), change.Positions.end());
	for(size_t i = 0; i < pairs->Items.size(); i += 2)
	{
		GainChange gain{};
		if(!ReadGain(pairs->Items[i], pairs->Items[i + 1], gain)) return TJS_E_INVALIDPARAM;
		change.Gains.push_back(std::move(gain));
	}
	std::lock_guard<std::mutex> lock(state->Mutex);
	for(const auto &gain : change.Gains)
		if(!state->Accepts(gain)) return TJS_E_INVALIDPARAM;
	state->Delayed.push_back(std::move(change));
	if(result) result->Clear();
	return TJS_S_OK;
}

void RegisterMultiTrack()
{
	if(RegisteredCallbacks.Type() == tvtObject) return;
	const auto wave = WaveClass();
	if(wave.Type() != tvtObject) return;
	auto *object = wave.AsObjectNoAddRef();
	if(!object) return;
	tTJSVariant existing;
	if(object->PropGet(TJS_IGNOREPROP, TJS_W("multiTrackOpenCallbacks"), nullptr,
		&existing, object) != TJS_E_MEMBERNOTFOUND) return;
	auto callbacks = OwnDispatch(TJSCreateArrayObject());
	if(!callbacks) return;
	const tTJSVariant value(callbacks.get(), callbacks.get());
	if(TJS_SUCCEEDED(object->PropSet(TJS_MEMBERENSURE | TJS_IGNOREPROP | TJS_STATICMEMBER,
		TJS_W("multiTrackOpenCallbacks"), nullptr, &value, object)))
	{
		RegisteredWaveClass = wave;
		RegisteredCallbacks = value;
		TVPRegisterWaveDecoderCreator(&Creator);
	}
}

void UnregisterMultiTrack()
{
	if(RegisteredCallbacks.Type() != tvtObject) return;
	TVPUnregisterWaveDecoderCreator(&Creator);
	OpenTracks.clear();
	auto *object = RegisteredWaveClass.AsObjectNoAddRef();
	tTJSVariant current;
	if(TJS_SUCCEEDED(object->PropGet(TJS_IGNOREPROP, TJS_W("multiTrackOpenCallbacks"),
		nullptr, &current, object)) && current.Type() == tvtObject)
	{
		const auto &installed = RegisteredCallbacks.AsObjectClosureNoAddRef();
		const auto &active = current.AsObjectClosureNoAddRef();
		if(installed.Object == active.Object && installed.ObjThis == active.ObjThis)
			object->DeleteMember(0, TJS_W("multiTrackOpenCallbacks"), nullptr, object);
	}
	RegisteredCallbacks.Clear();
	RegisteredWaveClass.Clear();
}
}

std::shared_ptr<tTVPWuMultiTrackState> TVPGetWuMultiTrackState(tTVPWaveDecoder *decoder)
{
	if(auto *track = dynamic_cast<MultiTrackDecoder *>(decoder)) return track->State;
	return {};
}

void TVPNotifyWuMultiTrackOpened(const std::shared_ptr<tTVPWuMultiTrackState> &state)
{
	if(!state) return;
	for(auto it = OpenTracks.begin(); it != OpenTracks.end(); )
	{
		if(it->second.expired()) it = OpenTracks.erase(it);
		else ++it;
	}
	if(!state->ID.IsEmpty()) OpenTracks[state->ID.AsStdString()] = state;

	const auto wave = WaveClass();
	if(wave.Type() != tvtObject) return;
	auto *object = wave.AsObjectNoAddRef();
	tTJSVariant callbacks;
	if(!object || TJS_FAILED(object->PropGet(0, TJS_W("multiTrackOpenCallbacks"),
		nullptr, &callbacks, object))) return;
	auto *array = ArrayInstance(callbacks);
	if(!array || array->Items.empty()) return;
	const auto handlers = array->Items;
	tTJSVariant args[5];
	args[0] = state->ID;
	if(!state->ID.IsEmpty())
	{
		auto names = OwnDispatch(TJSCreateArrayObject());
		args[3] = tTJSVariant(names.get(), names.get());
		auto *list = ArrayInstance(args[3]);
		if(!list) return;
		for(const auto &track : state->Tracks)
			list->Items.emplace_back(ttstr(track.Name));
	}
	tTJSVariant *parameters[] = {&args[0], &args[1], &args[2], &args[3], &args[4]};
	for(const auto &handler : handlers)
		if(handler.Type() == tvtObject && handler.AsObjectNoAddRef())
			handler.AsObjectClosureNoAddRef().FuncCall(0, nullptr, nullptr, nullptr,
				5, parameters, nullptr);
}

NCB_ATTACH_FUNCTION(setMultiTrackMask, WaveSoundBuffer, SetMask);
NCB_ATTACH_FUNCTION(setDelayMultiTrackMask, WaveSoundBuffer, SetDelayedMask);
NCB_POST_REGIST_CALLBACK(RegisterMultiTrack);
NCB_PRE_UNREGIST_CALLBACK(UnregisterMultiTrack);

extern "C" void krkrsdl2_link_wumultitrack_plugin() {}
