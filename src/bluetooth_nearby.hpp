#pragma once

#include <string>
#include <string_view>

namespace nearby {
inline constexpr int presenceChannel = 18;
inline constexpr std::string_view signature = "TerMess/1 ";
int advertise(const std::string& nickname);
int scan();
int printLocalAddress();
}
