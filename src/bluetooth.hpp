#pragma once

#include <string>
#include <string_view>

int bluetoothChat(const std::string& name, std::string_view target, bool control = false);
