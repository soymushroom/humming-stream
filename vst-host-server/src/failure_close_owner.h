#pragma once

#include "close_result.h"
#include "failure_close.h"
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#ifdef HUMMING_CLOSE_OWNER_TESTING
#include <functional>
#endif

namespace humming
{
// All operations are confined to the message thread.
class FailureCloseOwner
{
public:
    using Id = std::uint64_t;
    enum class QuitAuthority { none, automatic, confirmedFailure };

    bool begin()
    {
        if (pumping_ || effect_ != FailureClose::Action::wait || confirming_ ||
            (active_ && (!accepted_ || !canReconfirm_)) ||
            epoch_ == std::numeric_limits<Id>::max() ||
            (!active_ && operation_ == std::numeric_limits<Id>::max()))
            return false;
        auto next = active_ ? close_ : FailureClose{};
        if (active_) next.requireConfirmation();
        else if (!next.begin(true)) return false;
        close_ = std::move(next);
        if (!active_)
        {
            ++operation_;
            active_ = true;
            accepted_ = false;
        }
        ++epoch_;
        confirming_ = true;
        canReconfirm_ = false;
        ++revision_;
        return true;
    }

    bool beginAutomatic()
    {
        if (active_ || !begin()) return false;
        automatic_ = true;
        return true;
    }

    bool promoteToFailure(Id operation) noexcept
    {
        if (pumping_ || !active_ || !accepted_ || !automatic_ || operation != operation_ ||
            epoch_ == std::numeric_limits<Id>::max())
            return false;
        automatic_ = false;
        if (effect_ == FailureClose::Action::reportError)
        {
            ++revision_;
            return true;
        }
        close_.requireConfirmation();
        confirming_ = true;
        canReconfirm_ = answerPending_ = false;
        claimed_ = false;
        effect_ = FailureClose::Action::wait;
        decision_ = {};
        ++epoch_;
        ++revision_;
        return true;
    }

    bool submission(Id operation, bool accepted) noexcept
    {
        if (!active_ || accepted_ || operation != operation_) return false;
        if (accepted) accepted_ = true;
        else clear();
        ++revision_;
        return true;
    }

    bool answer(Id epoch, bool accepted) noexcept
    {
        if (!active_ || !accepted_ || !confirming_ || answerPending_ || epoch != epoch_)
            return false;
        answer_ = accepted;
        answerPending_ = true;
        ++revision_;
        return true;
    }

    bool acceptResult(Id operation, std::shared_ptr<const CloseResult> result) noexcept
    {
        if (!active_ || !accepted_ || operation != operation_ || !result || result_) return false;
        result_ = std::move(result);
        ++revision_;
        return true;
    }

    void pump()
    {
        if (pumping_ || !active_ || !accepted_ || effect_ != FailureClose::Action::wait) return;
        const bool applyResult = result_ && !resultApplied_;
        if (!applyResult && !answerPending_) return;
        struct Guard
        {
            bool& flag;
            explicit Guard(bool& value) : flag(value) { flag = true; }
            ~Guard() { flag = false; }
        } guard(pumping_);
        const auto revision = revision_;
        auto next = close_;
        auto decision = applyResult ? next.saveFinished(result_->code, result_->message) : next.answer(answer_);
        if (decision.action != FailureClose::Action::wait &&
            effectId_ == std::numeric_limits<Id>::max())
            throw std::overflow_error("close effect id exhausted");
#ifdef HUMMING_CLOSE_OWNER_TESTING
        if (beforeCommit_) beforeCommit_();
#endif
        if (revision != revision_) return;
        close_ = std::move(next);
        if (applyResult) resultApplied_ = true;
        else
        {
            answerPending_ = false;
            confirming_ = false;
            canReconfirm_ = !answer_;
        }
        decision_ = std::move(decision);
        effect_ = decision_.action;
        if (effect_ != FailureClose::Action::wait) ++effectId_;
        ++revision_;
    }

    bool claim(Id effect) noexcept
    {
        if (!active_ || effect_ == FailureClose::Action::wait || effect != effectId_ || claimed_) return false;
        claimed_ = true;
        return true;
    }

    bool visible(Id effect) noexcept
    {
        if (!active_ || effect_ != FailureClose::Action::reportError ||
            !claimed_ || effect != effectId_) return false;
        visible_ = true;
        return true;
    }

    bool acknowledge(Id effect) noexcept
    {
        if (!active_ || !visible_ || effect != effectId_) return false;
        clear();
        ++revision_;
        return true;
    }

    QuitAuthority quitAuthority(Id operation, Id effect) const noexcept
    {
        if (!active_ || !claimed_ || operation != operation_ || effect != effectId_ ||
            effect_ != FailureClose::Action::quit)
            return QuitAuthority::none;
        return automatic_ ? QuitAuthority::automatic : QuitAuthority::confirmedFailure;
    }
    bool appliedResultIs(const CloseResult* result) const noexcept
    {
        return active_ && resultApplied_ && result_ && result_.get() == result;
    }
    bool cancelledAndSettled() const noexcept
    {
        return active_ && accepted_ && !pumping_ && !confirming_ && !answerPending_ &&
               canReconfirm_ && resultApplied_ && effect_ == FailureClose::Action::wait;
    }
    bool confirmationApplied() const noexcept
    {
        return active_ && !confirming_ && !answerPending_;
    }
    bool clearCancelled() noexcept
    {
        if (!cancelledAndSettled()) return false;
        clear();
        ++revision_;
        return true;
    }

    Id operation() const noexcept { return operation_; }
    Id epoch() const noexcept { return epoch_; }
    Id effectId() const noexcept { return effectId_; }
    bool active() const noexcept { return active_; }
    FailureClose::Action effect() const noexcept { return effect_; }
    const FailureClose::Decision& decision() const noexcept { return decision_; }
#ifdef HUMMING_CLOSE_OWNER_TESTING
    void setBeforeCommit(std::function<void()> hook) { beforeCommit_ = std::move(hook); }
#endif

private:
    void clear() noexcept
    {
        active_ = accepted_ = confirming_ = canReconfirm_ = answerPending_ = false;
        resultApplied_ = claimed_ = visible_ = false;
        automatic_ = false;
        result_.reset();
        effect_ = FailureClose::Action::wait;
        decision_ = {};
    }
    static_assert(std::is_nothrow_move_assignable_v<FailureClose>);
    static_assert(std::is_nothrow_move_assignable_v<FailureClose::Decision>);
    FailureClose close_;
    FailureClose::Decision decision_;
    std::shared_ptr<const CloseResult> result_;
    Id operation_ = 0, epoch_ = 0, effectId_ = 0, revision_ = 0;
    FailureClose::Action effect_ = FailureClose::Action::wait;
    bool active_ = false, accepted_ = false, confirming_ = false, canReconfirm_ = false;
    bool answer_ = false, answerPending_ = false, resultApplied_ = false;
    bool claimed_ = false, visible_ = false, pumping_ = false, automatic_ = false;
#ifdef HUMMING_CLOSE_OWNER_TESTING
    std::function<void()> beforeCommit_;
#endif
};
}
