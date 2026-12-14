#include "playback_state.h"

#include <cstdlib>
#include <iostream>

using namespace humming;

void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

int main()
{
    PlaybackStateMachine p;
    PlaybackEffects effects;
    require(p.state() == PlaybackState::WaitingForData && !p.position(), "startup waits");
    require(!p.resume(effects), "cannot resume waiting");
    require(p.appended({"a", "0/1"}) && p.state() == PlaybackState::Playing, "new data starts");
    require(p.pause() && p.state() == PlaybackState::Paused, "pause");
    require(!p.pause(), "cannot pause twice");
    require(p.resume(effects) && !effects.endNotes && !effects.restoreNotes, "resume preserves notes");
    effects = p.skip({"b", "0/1"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Playing, "playing skip");
    p.pause();
    effects = p.skip({"a", "0/1"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Paused, "paused skip");
    require(p.resume(effects) && !effects.restoreNotes, "resume skipped-to position without restoring notes");
    p.reachedEnd();
    require(p.state() == PlaybackState::WaitingForData, "end waits");
    effects = p.skip({"a", "0/1"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::WaitingForData, "waiting skip");
    require(p.appended({"c", "0/1"}) && p.position()->measureId == "a",
            "append resumes from the waiting rewind position");
    p.reachedEnd();
    p.pause();
    effects = p.skip({"b", "0/1"});
    require(effects.endNotes && p.state() == PlaybackState::Paused, "waiting rewind while paused");
    require(p.appended({"d", "0/1"}) && p.state() == PlaybackState::Paused &&
            p.position()->measureId == "b", "paused append keeps the waiting rewind position");
    require(p.resume(effects) && p.state() == PlaybackState::Playing && !effects.restoreNotes, "resume appended range");
    effects = p.stop(ScorePosition{"a", "0/1"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Stopped, "stop");
    require(!p.appended({"e", "0/1"}) && !p.resume(effects), "stopped does not auto-resume");
    effects = p.skip({"b", "0/1"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Stopped, "stopped skip");
    effects = p.start({"a", "1/2"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Playing &&
            p.position()->beatOffset == "1/2", "start requests restoration");
    effects = p.seek({"b", "1/2"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Playing &&
            p.position()->measureId == "b" && p.position()->beatOffset == "1/2",
            "seek keeps playing and ends active notes");
    p.pause();
    effects = p.seek({"a", "1/4"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Paused &&
            p.position()->measureId == "a" && p.position()->beatOffset == "1/4",
            "seek keeps paused");
    require(p.resume(effects) && p.state() == PlaybackState::Playing && !effects.restoreNotes,
            "paused seek resumes without restoring notes");
    effects = p.stop(ScorePosition{"a", "0/1"});
    effects = p.seek({"b", "3/4"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Paused &&
            p.position()->measureId == "b" && p.position()->beatOffset == "3/4",
            "seek from stopped enters paused without starting playback");
    require(p.resume(effects) && p.state() == PlaybackState::Playing && !effects.restoreNotes,
            "stopped seek resumes from selected position");
    p.reachedEnd();
    effects = p.seek({"a", "1/2"});
    require(effects.endNotes && !effects.restoreNotes && p.state() == PlaybackState::Playing &&
            p.position()->measureId == "a", "seek from waiting starts at selected position");
    p.advance({"a", "1/1"});
    p.pause();
    p.advance({"b", "0/1"});
    require(p.position()->measureId == "a" && p.position()->beatOffset == "1/1", "paused position frozen");
}
