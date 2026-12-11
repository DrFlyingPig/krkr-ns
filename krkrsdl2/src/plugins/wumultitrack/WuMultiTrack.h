#pragma once

#include <memory>

class tTVPWaveDecoder;
class tTVPWuMultiTrackState;

// The queue backend captures the opened decoder's identity before delivering
// status events and checks it again before notifying script.
std::shared_ptr<tTVPWuMultiTrackState> TVPGetWuMultiTrackState(tTVPWaveDecoder *decoder);
void TVPNotifyWuMultiTrackOpened(const std::shared_ptr<tTVPWuMultiTrackState> &state);
