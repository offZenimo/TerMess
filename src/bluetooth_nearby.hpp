#pragma once

#include <string>
#include <string_view>

namespace nearby {
int advertise(const std::string& nickname);
int scan();
}
