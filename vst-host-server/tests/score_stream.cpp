#include "score_stream.h"
#include <sqlite3.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <thread>

using namespace humming;

void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

template<typename F>
void expect(const char* code, F action)
{
    try { action(); }
    catch (const ScoreError& e)
    {
        require(e.code == code, "unexpected error code");
        return;
    }
    require(false, "expected error");
}

void legacySingleNotesStayUnsupported()
{
    const std::string path = "legacy_pitch_score_test.sqlite";
    std::remove(path.c_str());
    const NotationCapabilities capabilities{{{"C", {"normal"}}}, {"C4"}, {"normal"}};
    const MeasureData single{"4/4", {{"0/1", "1/1", "singleNote", "C4", "normal"}}};
    Measure saved;
    {
        ScoreStream stream(path, capabilities);
        saved = stream.applyScoreBatch({AppendMeasures{{single}}}, 0).inserted[0];
    }
    sqlite3* db = nullptr;
    require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open legacy fixture");
    require(sqlite3_exec(db,
        "ALTER TABLE metadata RENAME TO previous_metadata;"
        "CREATE TABLE metadata (id INTEGER PRIMARY KEY CHECK(id=1), revision INTEGER NOT NULL);"
        "INSERT INTO metadata SELECT id,revision FROM previous_metadata;"
        "DROP TABLE previous_metadata;", nullptr, nullptr, nullptr) == SQLITE_OK, "create legacy metadata");
    sqlite3_close(db);
    for (int reopen = 0; reopen < 2; ++reopen)
    {
        ScoreStream stream(path, capabilities);
        const auto loaded = stream.getMeasure(saved.id);
        require(stream.revision() == 1 && loaded.id == saved.id && loaded.orderKey == saved.orderKey &&
                loaded.data.timeSignature == "4/4" && loaded.data.notes.size() == 1 &&
                loaded.data.notes[0].beatOffset == "0/1" && loaded.data.notes[0].duration == "1/1" &&
                loaded.data.notes[0].kind == "singleNote" && loaded.data.notes[0].notation == "C4" &&
                loaded.data.notes[0].articulation == "normal", "legacy score remains readable and unchanged");
        expect("InvalidScore", [&] { stream.applyScoreBatch({AppendMeasures{{single}}}, 1); });
        expect("InvalidScore", [&] { stream.applyScoreBatch({ReplaceMeasureRange{saved.id, 1, {single}}}, 1); });
        require(stream.revision() == 1 && stream.listMeasures({}, 10).measures.size() == 1 &&
                stream.readAhead(saved.id, 1)->measures[0].data.notes[0].notation == "C4",
                "rejected legacy single-note writes preserve score and revision");
    }
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}

int main() try
{
    legacySingleNotesStayUnsupported();
    const std::string path = "score_stream_test.sqlite";
    std::remove(path.c_str());
    const NotationCapabilities capabilities{{{"C", {"strumDown"}}}, {"C4"}, {"normal"}};
    const MeasureData good{"4/4", {{"0/1", "5/1", "singleNote", "C4", "normal"}}};
    MeasureData invalid = good;
    invalid.notes[0].beatOffset = "4/1";
    std::string first, second, last;
    {
        ScoreStream stream(path, capabilities);
        auto initial = stream.applyScoreBatch({AppendMeasures{{good, good, good}}}, 0);
        require(initial.revision == 1 && initial.inserted.size() == 3, "append");
        first = initial.inserted[0].id; second = initial.inserted[1].id; last = initial.inserted[2].id;
        require(first.size() == 36 && first[14] == '7' && (first[19] == '8' || first[19] == '9' || first[19] == 'a' || first[19] == 'b'), "UUIDv7");
        auto head = stream.applyScoreBatch({InsertMeasuresBefore{first, {good}}}, 1);
        require(stream.listMeasures({}, 2).measures[0].id == head.inserted[0].id, "head insert");
        auto mid = stream.applyScoreBatch({InsertMeasuresBefore{second, {good, good}}}, 2);
        auto page = stream.listMeasures({}, 100);
        require(page.measures[2].id == mid.inserted[0].id && page.measures[3].id == mid.inserted[1].id, "ordered middle insert");
        const auto lastKey = stream.getMeasure(last).orderKey;
        for (int i = 0; i < 80; ++i)
            stream.applyScoreBatch({InsertMeasuresBefore{second, {good}}}, stream.revision());
        require(stream.getMeasure(last).orderKey == lastKey, "rebalance must remain local");
        require(stream.getMeasure(first).id == first && stream.getMeasure(second).id == second, "stable IDs");
        page = stream.listMeasures({}, 1);
        require(page.nextCursor.has_value(), "next cursor");
        auto page2 = stream.listMeasures(page.nextCursor, 1);
        require(page.measures[0].id != page2.measures[0].id, "cursor advances");
        const auto rev = stream.revision();
        expect("MeasureNotFound", [&] { stream.applyScoreBatch({InsertMeasuresBefore{"missing", {good}}}, rev); });
        expect("RevisionConflict", [&] { stream.applyScoreBatch({AppendMeasures{{good}}}, rev - 1); });
        expect("InvalidArgument", [&] { stream.applyScoreBatch({ReplaceMeasureRange{first, 2, {good}}}, rev); });
        try
        {
            stream.applyScoreBatch({AppendMeasures{{good}}, ReplaceMeasureRange{first, 1, {invalid}}}, rev);
            require(false, "expected invalid score");
        }
        catch (const ScoreError& e)
        {
            require(e.code == "InvalidScore" && e.details.size() == 1 && e.details[0].measureId == first &&
                    e.details[0].noteIndex == 0 && e.details[0].reason == "beat offset outside measure",
                    "invalid batch returns precise note location");
        }
        require(stream.revision() == rev && stream.getMeasure(first).data.notes[0].beatOffset == "0/1", "invalid batch rolls back");
        stream.applyScoreBatch({ReplaceMeasureRange{first, 1, {invalid}}, ReplaceMeasureRange{first, 1, {good}}}, rev);
        require(stream.revision() == rev + 1, "validate only final state");
        expect("PlaybackConflict", [&] { stream.applyScoreBatch({InsertMeasuresBefore{first, {good}}}, rev + 1, {first, true}); });
        expect("PlaybackConflict", [&] { stream.applyScoreBatch({ReplaceMeasureRange{first, 1, {good}}}, rev + 1, {first, true}); });
        require(stream.revision() == rev + 1, "playback conflicts roll back");
        auto tempoRevision = stream.updateTempoMap(96.5,
            {{{first, "2/1"}, 120}, {{first, "1/2"}, 80}}, {}, rev + 1);
        auto tempo = stream.getTempoMap();
        require(tempo.revision == tempoRevision && tempo.defaultBpm == 96.5 &&
                tempo.points.size() == 2 && tempo.points[0].bpm == 80, "ordered persisted tempo");
        tempoRevision = stream.updateTempoMap(96.5, {{{first, "2/4"}, 90}},
                                             {{first, "4/2"}}, tempoRevision);
        tempo = stream.getTempoMap();
        require(tempo.points.size() == 1 && tempo.points[0].bpm == 90, "equivalent rational tempo positions");
        expect("RevisionConflict", [&] { stream.updateTempoMap(100, {}, {}, tempoRevision - 1); });
        expect("InvalidTempo", [&] { stream.updateTempoMap(0, {}, {}, tempoRevision); });
        expect("InvalidTempo", [&] { stream.updateTempoMap(100, {{{first, "0/1"}, std::numeric_limits<double>::infinity()}}, {}, tempoRevision); });
        expect("InvalidPosition", [&] { stream.updateTempoMap(100, {{{first, "5/1"}, 100}}, {}, tempoRevision); });
        MeasureData shorter{"1/16", {}};
        expect("InvalidScore", [&] { stream.applyScoreBatch({ReplaceMeasureRange{first, 1, {shorter}}}, tempoRevision); });
        require(stream.revision() == tempoRevision && stream.getTempoMap().defaultBpm == 96.5, "invalid tempo and score roll back");
        std::vector<TempoPoint> manyPoints;
        for (int i = 999; i >= 0; --i) manyPoints.push_back({{first, std::to_string(i) + "/1000"}, 101.0 + i});
        stream.updateTempoMap(96.5, manyPoints, {}, tempoRevision);
        tempo = stream.getTempoMap();
        require(tempo.points.size() == 1000 && tempo.points.front().bpm == 101 &&
                tempo.points.back().bpm == 1100, "bulk tempo upserts preserve exact position ordering");
        stream.updateTempoMap(96.5, {{{last, "4/1"}, 75}}, {}, stream.revision());
    }
    {
        ScoreStream a(path, capabilities), b(path, capabilities);
        require(a.getMeasure(first).id == first, "reopen persisted score");
        const auto persistedTempo = a.getTempoMap();
        require(persistedTempo.points.back().position.measureId == last &&
                persistedTempo.points.back().position.beatOffset == "4/1" &&
                persistedTempo.points.back().bpm == 75, "tail tempo survives reopen");
        const auto rev = a.revision();
        std::atomic<int> success{0}, conflict{0};
        auto write = [&](ScoreStream& s) {
            try { s.applyScoreBatch({AppendMeasures{{good}}}, rev); ++success; }
            catch (const ScoreError& e) { if (e.code == "RevisionConflict") ++conflict; else throw; }
        };
        std::thread t1(write, std::ref(a)), t2(write, std::ref(b));
        t1.join(); t2.join();
        require(success == 1 && conflict == 1, "concurrent stale write rejected");
        const auto next = a.skipPosition({last, "0/1"}, SkipDirection::next, 1);
        require(next.position && next.position->measureId != last &&
                a.readAhead(next.position->measureId, 1)->initialBpm == 75,
                "appended bar inherits persisted tail tempo");
    }
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}
catch (const std::exception& error)
{
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return 1;
}
