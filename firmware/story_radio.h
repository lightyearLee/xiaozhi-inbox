#pragma once

#include <cstdint>
#include <vector>
#include <string>

class AudioCodec;

namespace StoryRadio {
void Register();
void UpdateEpisodes(std::vector<std::string> urls);
bool Enabled();
bool SetEnabled(bool enabled, bool voice = false);
bool TakeVoiceHandoff();
void SetAlarm(bool ringing);
const char* Status();
void OutputForeground(AudioCodec* codec, std::vector<int16_t>& pcm, int reminder_floor);
}
