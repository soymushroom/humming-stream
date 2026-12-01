#pragma once

#include "failure_close_owner.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#ifdef HUMMING_CLOSE_WARNING_TESTING
#include <functional>
#endif

namespace humming
{
// The prepared owner must outlive the warning. All operations run on the message thread.
class CloseWarning
{
    class Window final : public juce::AlertWindow
    {
    public:
        Window(CloseWarning& owner, const juce::String& title, const juce::String& message)
            : juce::AlertWindow(title, message, juce::MessageBoxIconType::WarningIcon), owner_(owner)
        {
            addButton("OK", 1);
            getButton(0)->onClick = [this] { owner_.input_ = true; };
        }

        void userTriedToCloseWindow() override { owner_.input_ = true; }
        bool keyPressed(const juce::KeyPress& key) override
        {
            if (key.isKeyCode(juce::KeyPress::escapeKey))
            {
                owner_.input_ = true;
                return true;
            }
            return juce::AlertWindow::keyPressed(key);
        }

    private:
        CloseWarning& owner_;
    };

public:
    CloseWarning() = default;
    CloseWarning(const CloseWarning&) = delete;
    CloseWarning& operator=(const CloseWarning&) = delete;
    CloseWarning(CloseWarning&&) = delete;
    CloseWarning& operator=(CloseWarning&&) = delete;

    bool prepare(FailureCloseOwner& owner)
    {
        if (busy_ || window_ || owner.effect() != FailureClose::Action::reportError) return false;
        Guard guard(busy_);
        const auto effect = owner.effectId();
        const auto& decision = owner.decision();
        auto window = std::make_unique<Window>(*this, "Save failed", juce::String(decision.code) + ": " +
                                                                      juce::String(decision.message));
        window_ = std::move(window);
        effect_ = effect;
        if (!owner.claim(effect))
        {
            window_.reset();
            return false;
        }
        owner_ = &owner;
        return true;
    }

    bool prepareRenderNotice(FailureCloseOwner& owner)
    {
        if (busy_ || window_ || noticeCompleted_) return false;
        Guard guard(busy_);
        auto window = std::make_unique<Window>(*this, "Plugin processing failed",
            "Processing could not be confirmed. Restart required. "
            "No new save will be started; an existing save may still finish.");
        window_ = std::move(window);
        owner_ = &owner;
        notice_ = true;
        return true;
    }

    void pump(FailureCloseOwner& owner) noexcept
    {
        if (busy_ || !window_ || owner_ != &owner) return;
        Guard guard(busy_);
        try
        {
            if (!attempted_)
            {
                attempted_ = true;
                window_->enterModalState(false, nullptr, false);
#ifdef HUMMING_CLOSE_WARNING_TESTING
                if (afterEnter_) afterEnter_();
#endif
            }
            if (!acknowledged_)
            {
                if (!window_->isCurrentlyModal(false)) return;
                if (!window_->isShowing()) window_->setVisible(true);
                if (!window_->isShowing()) return;
                if (!visible_)
                {
                    if (!notice_ && !owner.visible(effect_)) return;
                    visible_ = true;
                }
                if (!input_ || (!notice_ && !owner.acknowledge(effect_))) return;
                acknowledged_ = true;
            }
            if (window_->isCurrentlyModal(false)) window_->exitModalState(1);
            window_->setVisible(false);
            if (window_->isCurrentlyModal(false) || window_->isShowing()) return;
            window_.reset();
            owner_ = nullptr;
            noticeCompleted_ |= notice_;
            notice_ = false;
            attempted_ = visible_ = input_ = acknowledged_ = false;
        }
        catch (...) {}
    }

    bool active() const noexcept { return static_cast<bool>(window_); }
    bool takeRenderNoticeCompletion() noexcept
    {
        const auto completed = noticeCompleted_;
        noticeCompleted_ = false;
        return completed;
    }
#ifdef HUMMING_CLOSE_WARNING_TESTING
    void setAfterEnter(std::function<void()> hook) { afterEnter_ = std::move(hook); }
    const void* windowForTest() const noexcept { return window_.get(); }
    bool showingForTest() const { return window_ && window_->isShowing(); }
    void pressForTest() { if (window_) window_->getButton(0)->triggerClick(); }
    bool inputForTest() const noexcept { return input_; }
    void dismissForTest() { if (window_) { window_->exitModalState(); window_->setVisible(false); } }
#endif

private:
    struct Guard
    {
        bool& flag;
        explicit Guard(bool& value) noexcept : flag(value) { flag = true; }
        ~Guard() { flag = false; }
    };
    std::unique_ptr<Window> window_;
    FailureCloseOwner* owner_ = nullptr;
    FailureCloseOwner::Id effect_ = 0;
    bool busy_ = false, attempted_ = false, visible_ = false, input_ = false, acknowledged_ = false;
    bool notice_ = false, noticeCompleted_ = false;
#ifdef HUMMING_CLOSE_WARNING_TESTING
    std::function<void()> afterEnter_;
#endif
};
}
