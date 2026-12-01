#include "failure_close.h"
#define HUMMING_CLOSE_OWNER_TESTING 1
#include "failure_close_owner.h"
#include "close_quit_commit.h"
#include "failure_quit_gate.h"
#include <atomic>
#include <iostream>
#include <new>
#include <thread>

bool testFailureQuitGate()
{
    using humming::FailureQuitGate;
    bool ok = true;
    {
        FailureQuitGate gate;
        ok &= !gate.commitConfirmedFailureQuit() && gate.reportFailure() &&
              !gate.commitNormalQuit() && gate.commitConfirmedFailureQuit() &&
              !gate.commitConfirmedFailureQuit() && gate.failureReported() && gate.quitCommitted();
    }
    {
        FailureQuitGate gate;
        ok &= gate.commitNormalQuit() && !gate.reportFailure() &&
              gate.failureReported() && gate.quitCommitted() && !gate.commitConfirmedFailureQuit();
    }
    for (int i = 0; i < 128; ++i)
    {
        FailureQuitGate gate;
        std::atomic<bool> go{false};
        bool failureBeforeQuit = false;
        std::thread render([&] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            failureBeforeQuit = gate.reportFailure();
        });
        go.store(true, std::memory_order_release);
        const auto quitFirst = gate.commitNormalQuit();
        render.join();
        ok &= failureBeforeQuit != quitFirst && gate.failureReported();
        if (failureBeforeQuit) ok &= gate.commitConfirmedFailureQuit();
        ok &= gate.quitCommitted();
    }
    return ok;
}

bool testCloseQuitCommit()
{
    using namespace humming;
    using Action = FailureClose::Action;
    bool ok = true;
    {
        FailureCloseOwner normal;
        FailureQuitGate normalGate;
        ok &= normal.beginAutomatic() && normal.submission(normal.operation(), true) &&
              normal.answer(normal.epoch(), true);
        normal.pump();
        ok &= normal.acceptResult(normal.operation(), std::make_shared<CloseResult>());
        normal.pump();
        ok &= normal.claim(normal.effectId()) &&
              commitCloseQuit(normal, normalGate, normal.operation(), normal.effectId(), false) &&
              !normalGate.failureReported() && normalGate.quitCommitted();
    }
    {
        FailureCloseOwner failedSave;
        FailureQuitGate failedGate;
        ok &= failedSave.beginAutomatic() && failedSave.submission(failedSave.operation(), true) &&
              failedSave.answer(failedSave.epoch(), true);
        failedSave.pump();
        ok &= failedSave.acceptResult(failedSave.operation(),
                                      std::make_shared<CloseResult>(CloseResult{"PluginStateRecoveryRequired", "keep"}));
        failedSave.pump();
        ok &= failedSave.effect() == Action::reportError && failedSave.claim(failedSave.effectId()) &&
              failedGate.reportFailure() &&
              !commitCloseQuit(failedSave, failedGate, failedSave.operation(), failedSave.effectId(), false) &&
              !failedGate.quitCommitted();
    }
    FailureCloseOwner owner;
    FailureQuitGate gate;
    ok &= owner.beginAutomatic();
    const auto operation = owner.operation();
    ok &= owner.submission(operation, true) && owner.answer(owner.epoch(), true);
    owner.pump();
    ok &= owner.acceptResult(operation, std::make_shared<CloseResult>());
    owner.pump();
    const auto oldEffect = owner.effectId();
    ok &= owner.effect() == Action::quit && !commitCloseQuit(owner, gate, operation, oldEffect, false) &&
          owner.claim(oldEffect) && !commitCloseQuit(owner, gate, operation + 1, oldEffect, false) &&
          !commitCloseQuit(owner, gate, operation, oldEffect, true);
    ok &= gate.reportFailure() && !commitCloseQuit(owner, gate, operation, oldEffect, false) &&
          owner.promoteToFailure(operation) && !commitCloseQuit(owner, gate, operation, oldEffect, false);
    const auto oldEpoch = owner.epoch();
    ok &= owner.answer(oldEpoch, false);
    owner.pump();
    ok &= owner.begin() && !owner.answer(oldEpoch, true) && owner.answer(owner.epoch(), true);
    owner.pump();
    const auto effect = owner.effectId();
    ok &= effect != oldEffect && owner.claim(effect) &&
          !commitCloseQuit(owner, gate, operation, oldEffect, false) &&
          !commitCloseQuit(owner, gate, operation, effect, true) &&
          commitCloseQuit(owner, gate, operation, effect, false) && gate.quitCommitted() &&
          !commitCloseQuit(owner, gate, operation, effect, false);
    return ok;
}

bool testOwner()
{
    using namespace humming;
    using Action = FailureClose::Action;
    bool ok = true;
    for (bool resultFirst : {false, true})
    {
        FailureCloseOwner owner;
        ok &= owner.begin();
        const auto operation = owner.operation(), epoch = owner.epoch();
        ok &= owner.submission(operation, true);
        auto result = std::make_shared<CloseResult>(CloseResult{"PluginStateError", "failed"});
        if (resultFirst) { ok &= owner.acceptResult(operation, result); owner.pump(); }
        ok &= owner.answer(epoch, false);
        owner.pump();
        if (!resultFirst) { ok &= owner.acceptResult(operation, result); owner.pump(); }
        ok &= owner.effect() == Action::reportError && owner.decision().code == "PluginStateError" &&
              owner.decision().message == "failed" && !owner.cancelledAndSettled() && !owner.clearCancelled();
        const auto effect = owner.effectId();
        ok &= !owner.acknowledge(effect) && !owner.begin() && owner.claim(effect) &&
              !owner.claim(effect) && owner.visible(effect) && !owner.acknowledge(effect + 1) &&
              owner.acknowledge(effect) && !owner.active();
    }
    for (bool resultFirst : {false, true})
    {
        FailureCloseOwner owner;
        ok &= owner.begin() && owner.submission(owner.operation(), true);
        const auto operation = owner.operation();
        ok &= !owner.cancelledAndSettled() && !owner.clearCancelled();
        if (resultFirst) { ok &= owner.acceptResult(operation, std::make_shared<CloseResult>()); owner.pump(); }
        ok &= owner.answer(owner.epoch(), false);
        owner.pump();
        if (!resultFirst)
        {
            ok &= !owner.cancelledAndSettled() && !owner.clearCancelled() &&
                  owner.acceptResult(operation, std::make_shared<CloseResult>());
            owner.pump();
        }
        ok &= owner.cancelledAndSettled() && owner.clearCancelled() && !owner.active() &&
              !owner.clearCancelled();
    }
    {
        FailureCloseOwner owner;
        ok &= owner.begin();
        const auto operation = owner.operation(), oldEpoch = owner.epoch();
        ok &= owner.submission(operation, true) && owner.answer(oldEpoch, false);
        owner.pump();
        ok &= owner.active() && owner.begin() && owner.operation() == operation && owner.epoch() != oldEpoch;
        ok &= !owner.answer(oldEpoch, true) && owner.answer(owner.epoch(), true);
        owner.pump();
        ok &= !owner.begin() && owner.acceptResult(operation, std::make_shared<CloseResult>());
        owner.pump();
        ok &= owner.effect() == Action::quit && owner.claim(owner.effectId()) &&
              !owner.claim(owner.effectId()) && !owner.acknowledge(owner.effectId());
    }
    {
        FailureCloseOwner owner;
        ok &= owner.begin();
        const auto oldOperation = owner.operation();
        ok &= owner.submission(oldOperation, false) && !owner.active() && owner.begin() &&
              owner.operation() != oldOperation && owner.submission(owner.operation(), true) &&
              !owner.acceptResult(oldOperation, std::make_shared<CloseResult>());
        auto result = std::make_shared<CloseResult>(CloseResult{"PluginStateError", "keep"});
        ok &= owner.acceptResult(owner.operation(), result);
        int attempts = 0;
        owner.setBeforeCommit([&] { ++attempts; throw std::bad_alloc(); });
        try { owner.pump(); ok = false; }
        catch (const std::bad_alloc&) {}
        ok &= owner.active() && owner.effect() == Action::wait && attempts == 1;
        owner.setBeforeCommit([&] {
            ok &= owner.answer(owner.epoch(), true);
            owner.pump();
        });
        owner.pump();
        owner.setBeforeCommit({});
        ok &= owner.effect() == Action::wait;
        owner.pump();
        owner.pump();
        ok &= owner.effect() == Action::reportError && owner.decision().message == "keep";
    }
    for (bool resultFirst : {false, true})
    {
        FailureCloseOwner owner;
        ok &= owner.beginAutomatic();
        const auto operation = owner.operation(), oldEpoch = owner.epoch();
        ok &= owner.submission(operation, true) && owner.answer(oldEpoch, true);
        owner.pump();
        if (resultFirst)
        {
            ok &= owner.acceptResult(operation, std::make_shared<CloseResult>());
            owner.pump();
            ok &= owner.effect() == Action::quit && owner.claim(owner.effectId());
        }
        const auto oldEffect = owner.effectId();
        ok &= owner.promoteToFailure(operation) && owner.operation() == operation &&
              owner.epoch() != oldEpoch && owner.effect() == Action::wait &&
              !owner.claim(oldEffect) && !owner.answer(oldEpoch, true) &&
              owner.answer(owner.epoch(), false);
        owner.pump();
        ok &= owner.active() && owner.begin() && owner.operation() == operation &&
              owner.answer(owner.epoch(), true);
        owner.pump();
        if (!resultFirst)
        {
            ok &= owner.acceptResult(operation, std::make_shared<CloseResult>());
            owner.pump();
        }
        ok &= owner.effect() == Action::quit && owner.effectId() != oldEffect;
    }
    {
        FailureCloseOwner owner;
        ok &= owner.beginAutomatic() && owner.submission(owner.operation(), true) &&
              owner.answer(owner.epoch(), true);
        owner.pump();
        ok &= owner.acceptResult(owner.operation(),
                                 std::make_shared<CloseResult>(CloseResult{"PluginStateError", "failed"}));
        owner.pump();
        const auto effect = owner.effectId();
        ok &= owner.effect() == Action::reportError && owner.promoteToFailure(owner.operation()) &&
              owner.effect() == Action::reportError && owner.effectId() == effect &&
              owner.decision().message == "failed";
    }
    {
        FailureCloseOwner owner;
        ok &= owner.beginAutomatic() && owner.submission(owner.operation(), true) &&
              owner.answer(owner.epoch(), true) &&
              owner.acceptResult(owner.operation(),
                                 std::make_shared<CloseResult>(CloseResult{"PluginStateError", "keep"}));
        owner.pump();
        ok &= owner.effect() == Action::wait && owner.promoteToFailure(owner.operation()) &&
              owner.answer(owner.epoch(), false);
        owner.pump();
        ok &= owner.effect() == Action::reportError && owner.decision().message == "keep";
    }
    return ok;
}

int main()
{
    using humming::FailureClose;
    using Action = FailureClose::Action;
    bool ok = testOwner() && testFailureQuitGate() && testCloseQuitCommit();
    {
        FailureClose close;
        ok &= close.begin(true) && !close.begin(true);
        ok &= close.saveFinished("", "").action == Action::wait;
        ok &= close.answer(false).action == Action::wait;
        ok &= close.begin(false) && close.answer(true).action == Action::quit;
    }
    {
        FailureClose close;
        ok &= close.begin(true) && close.saveFinished("", "").action == Action::wait;
        ok &= close.answer(true).action == Action::quit;
    }
    {
        FailureClose close;
        ok &= close.begin(true);
        ok &= close.saveFinished("PluginStateRecoveryRequired", "preserve").action == Action::wait;
        const auto result = close.answer(true);
        ok &= result.action == Action::reportError &&
              result.code == "PluginStateRecoveryRequired" && result.message == "preserve";
        ok &= close.begin(false) && close.answer(true).action == Action::quit;
    }
    {
        FailureClose close;
        ok &= close.begin(true) && close.saveFinished("PluginStateError", "write failed").action == Action::wait;
        const auto result = close.answer(false);
        ok &= result.action == Action::reportError && result.code == "PluginStateError";
    }
    for (const bool accepted : {false, true})
    {
        FailureClose close;
        ok &= close.begin(true) && close.answer(accepted).action == Action::wait;
        const auto result = close.saveFinished("PluginStateError", "write failed");
        ok &= result.action == Action::reportError && result.code == "PluginStateError" &&
              result.message == "write failed";
    }
    {
        FailureClose close;
        ok &= close.begin(true) && close.answer(true).action == Action::wait;
        ok &= close.saveFinished("", "").action == Action::quit;
    }
    {
        FailureClose close;
        ok &= close.begin(true) && close.answer(false).action == Action::wait;
        ok &= close.begin(true) && close.answer(false).action == Action::wait;
        ok &= close.saveFinished("", "").action == Action::wait;
    }
    if (!ok) std::cerr << "failure-close decision sequence failed\n";
    return ok ? 0 : 1;
}
