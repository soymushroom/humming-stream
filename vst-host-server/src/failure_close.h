#pragma once

#include <string>
#include <utility>

namespace humming
{
class FailureClose
{
public:
    enum class Action { wait, quit, reportError };
    struct Decision
    {
        Action action = Action::wait;
        std::string code;
        std::string message;
    };

    bool begin(bool savePending)
    {
        if (confirming_) return false;
        confirming_ = true;
        accepted_ = false;
        pending_ = savePending;
        error_.clear();
        message_.clear();
        return true;
    }

    void requireConfirmation() noexcept
    {
        confirming_ = true;
        accepted_ = false;
    }

    Decision saveFinished(std::string error, std::string message)
    {
        pending_ = false;
        error_ = std::move(error);
        message_ = std::move(message);
        return decide();
    }

    Decision answer(bool accepted)
    {
        confirming_ = false;
        accepted_ = accepted;
        return decide();
    }

private:
    Decision decide()
    {
        if (confirming_ || pending_) return {};
        if (!error_.empty())
        {
            accepted_ = false;
            auto result = Decision{Action::reportError, std::move(error_), std::move(message_)};
            error_.clear();
            return result;
        }
        return {accepted_ ? Action::quit : Action::wait, {}, {}};
    }
    bool confirming_ = false, accepted_ = false, pending_ = false;
    std::string error_, message_;
};
}
