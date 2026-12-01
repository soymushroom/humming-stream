#pragma once

#include "failure_close_owner.h"
#include "failure_quit_gate.h"

namespace humming
{
inline bool commitCloseQuit(const FailureCloseOwner& owner, FailureQuitGate& gate,
                            FailureCloseOwner::Id operation, FailureCloseOwner::Id effect,
                            bool warningActive) noexcept
{
    if (warningActive) return false;
    switch (owner.quitAuthority(operation, effect))
    {
        case FailureCloseOwner::QuitAuthority::automatic: return gate.commitNormalQuit();
        case FailureCloseOwner::QuitAuthority::confirmedFailure: return gate.commitConfirmedFailureQuit();
        case FailureCloseOwner::QuitAuthority::none: return false;
    }
    return false;
}
}
