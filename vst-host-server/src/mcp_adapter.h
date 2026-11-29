#pragma once

#include "score_commands.h"
#include <optional>
#include <string>

namespace humming
{
class McpAdapter
{
public:
    explicit McpAdapter(ScoreCommands& commands);
    // Notifications intentionally return no response.
    std::optional<std::string> handleLine(const std::string& line);
private:
    ScoreCommands& commands;
};
}
