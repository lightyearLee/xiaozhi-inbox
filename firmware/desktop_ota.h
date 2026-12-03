#pragma once

#include <string>

namespace DesktopOta {
struct Status {
    std::string message;
    bool ready = false;
    bool busy = false;
};

void Check();
void Install();
bool Installing();
Status GetStatus();
void StartBootCheck();
void ConfirmBoot();
}
