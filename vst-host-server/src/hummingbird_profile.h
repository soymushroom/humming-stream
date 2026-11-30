#pragma once

#include "hummingbird_midi.h"

#include <filesystem>
#include <string_view>

namespace humming
{
HummingbirdProfile parseHummingbirdProfile(std::string_view yaml);
HummingbirdProfile loadHummingbirdProfile(const std::filesystem::path& path);
}
