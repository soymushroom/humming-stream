#include "score_playback_plan.h"

#include <algorithm>

namespace humming
{
bool installScorePlan(RealtimeMidi& renderer, const PreparedScorePlan& prepared,
                      std::int64_t currentRevision, std::span<RenderMidiEvent> cleanup,
                      std::size_t& written) noexcept
{
    written = 0;
    if (!prepared.plan || prepared.revision != currentRevision) return false;
    auto candidate = renderer;
    std::array<RenderMidiEvent, 16 * 128> events{};
    std::size_t count = 0;
    if (prepared.mode == PlanMode::startOrSeek || prepared.mode == PlanMode::initialAppend)
    {
        if (!candidate.render(PlaybackState::Stopped, 1, events, count)) return false;
    }
    else if (prepared.mode == PlanMode::tempoChange || prepared.mode == PlanMode::tempoChangeFromLedger)
    {
        if (prepared.replacePending)
        {
            if (!candidate.retime(prepared.retimes)) return false;
        }
        else if (prepared.retainPreparation)
        {
            if (!candidate.continuePreparation(*prepared.plan) || !candidate.retime(prepared.retimes))
                return false;
        }
        else if (!candidate.cancelPending(events, count) || !candidate.retime(prepared.retimes)) return false;
    }
    else if (prepared.mode == PlanMode::continuation || prepared.mode == PlanMode::waitingContinuation)
    {
        if ((!prepared.replacePending && !candidate.detach()) || !candidate.retime(prepared.retimes)) return false;
    }
    else return false;
    if (count > cleanup.size() ||
        (prepared.replacePending ? !candidate.replacePending(*prepared.plan) :
         !prepared.retainPreparation && !candidate.attach(*prepared.plan))) return false;
    std::copy_n(events.begin(), count, cleanup.begin());
    renderer = candidate;
    written = count;
    return true;
}
}
