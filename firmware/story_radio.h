#pragma once

#include <cstdint>
#include <vector>
#include <string>

class AudioCodec;

namespace StoryRadio {
enum class State { Connecting, Buffering, Playing, Reconnecting };
enum class SleepDisplay { Normal, Quiet, Dim, Off };
struct Playback {
    State state;
    unsigned reserve_ms;
    unsigned level;
    unsigned progress;
    unsigned sleep_seconds;
};

void Register();
void UpdateLiveSources(std::string aac, std::string mp3);
bool Enabled();
bool SetEnabled(bool enabled, bool voice = false);
bool TakeVoiceHandoff();
void SetAlarm(bool ringing);
Playback GetPlayback();
SleepDisplay GetSleepDisplay();
void OutputForeground(AudioCodec* codec, std::vector<int16_t>& pcm, int reminder_floor);
}
