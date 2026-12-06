#include "score_stream.h"
#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <thread>
#include <utility>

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
        if (e.code != code) std::cerr << "expected " << code << ", got " << e.code << ": " << e.what() << '\n';
        require(e.code == code, "unexpected error code");
        return;
    }
    require(false, "expected error");
}

void appendLegacyString(std::string& data, const std::string& value)
{
    const auto size = static_cast<std::uint64_t>(value.size());
    for (int i = 0; i < 8; ++i) data.push_back(static_cast<char>(size >> (i * 8)));
    data += value;
}

void legacyScoreBlobsRemainReadable()
{
    const std::string path = "legacy_velocity_score_test.sqlite";
    std::remove(path.c_str());
    const NotationCapabilities capabilities{{{"C", {"strumDown"}}}, {}, {}};
    const MeasureData measure{"4/4", {{"0/1", "1/1", "chord", "C", "strumDown"}}};
    std::string id;
    {
        ScoreStream stream(path, capabilities);
        id = stream.applyScoreBatch({AppendMeasures{{measure}}}, 0).inserted.front().id;
    }

    std::string legacy;
    appendLegacyString(legacy, measure.timeSignature);
    for (const auto& note : measure.notes)
    {
        appendLegacyString(legacy, note.beatOffset);
        appendLegacyString(legacy, note.duration);
        appendLegacyString(legacy, note.kind);
        appendLegacyString(legacy, note.notation);
        appendLegacyString(legacy, note.articulation);
    }
    sqlite3* db = nullptr;
    require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open legacy velocity fixture");
    sqlite3_stmt* statement = nullptr;
    require(sqlite3_prepare_v2(db, "UPDATE measures SET data=? WHERE id=?", -1,
                               &statement, nullptr) == SQLITE_OK,
            "prepare legacy velocity blob");
    sqlite3_bind_blob(statement, 1, legacy.data(), static_cast<int>(legacy.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    require(sqlite3_step(statement) == SQLITE_DONE, "write legacy velocity blob");
    sqlite3_finalize(statement);
    sqlite3_close(db);

    {
        ScoreStream stream(path, capabilities);
        const auto loaded = stream.getMeasure(id);
        require(loaded.data.notes.size() == 1 && !loaded.data.notes[0].velocity,
                "legacy score note reads without a velocity");
        stream.applyScoreBatch({ReplaceMeasureRange{id, 1, {loaded.data}}}, stream.revision());
        auto updated = loaded.data;
        updated.notes[0].velocity = 84;
        stream.applyScoreBatch({ReplaceMeasureRange{id, 1, {updated}}}, stream.revision());
    }
    {
        ScoreStream stream(path, capabilities);
        require(stream.getMeasure(id).data.notes[0].velocity == 84,
                "velocity persists after updating a legacy score");
    }

    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}

void legacySingleNotesStayUnsupported()
{
    const NotationCapabilities capabilities{{{"C", {"normal"}}}, {"E3"}, {"normal"}};
    const MeasureData mixed{"4/4", {
        {"0/1", "1/1", "singleNote", "E3", "normal"},
        {"1/1", "1/1", "chord", "C", "normal"}}};
    const MeasureData chordOnly{"4/4", {{"0/1", "1/1", "chord", "C", "normal"}}};

    for (const auto& [kind, legacyValue] : std::vector<std::pair<std::string, std::string>>{
             {"untagged", ""}, {"scientific", "scientific-pitch-v1"}, {"unknown", "future-notation-v9"}})
    {
        const auto path = "legacy_" + kind + "_score_test.sqlite";
        std::remove(path.c_str());
        std::string id;
        {
            ScoreStream fresh(path, capabilities);
            id = fresh.applyScoreBatch({AppendMeasures{{mixed}}}, 0).inserted[0].id;
            fresh.updateTempoMap(90, {}, {}, 1);
        }

        sqlite3* db = nullptr;
        require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open score notation fixture");
        if (kind == "untagged")
        {
            require(sqlite3_exec(db,
                "ALTER TABLE metadata RENAME TO previous_metadata;"
                "CREATE TABLE metadata (id INTEGER PRIMARY KEY CHECK(id=1), revision INTEGER NOT NULL);"
                "INSERT INTO metadata SELECT id,revision FROM previous_metadata;"
                "DROP TABLE previous_metadata;", nullptr, nullptr, nullptr) == SQLITE_OK,
                "create untagged metadata");
        }
        else
        {
            const auto update = "UPDATE metadata SET single_note_notation='" + legacyValue + "' WHERE id=1";
            require(sqlite3_exec(db, update.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
                    "set legacy notation metadata");
        }
        sqlite3_close(db);

        {
            ScoreStream legacy(path, capabilities);
            const auto loaded = legacy.getMeasure(id);
            require(legacy.revision() == 2 && loaded.data.notes.size() == 2 &&
                    loaded.data.notes[0].notation == "E3" &&
                    loaded.data.notes[1].notation == "C" &&
                    legacy.getTempoMap().defaultBpm == 90,
                    "legacy notes and tempo remain readable without reinterpretation");
            expect("InvalidScore", [&] { legacy.applyScoreBatch({AppendMeasures{{mixed}}}, 2); });
            expect("InvalidScore", [&] {
                legacy.applyScoreBatch({ReplaceMeasureRange{id, 1, {mixed}}}, 2);
            });
            require(legacy.revision() == 2, "rejected single-note writes preserve revision");
            legacy.applyScoreBatch({AppendMeasures{{chordOnly}}}, 2);
            require(legacy.updateTempoMap(96.5, {}, {}, 3) == 4 &&
                    legacy.getTempoMap().defaultBpm == 96.5,
                    "chord and tempo writes remain available");
            const auto stillSaved = legacy.getMeasure(id);
            const auto finalPage = legacy.listMeasures({}, 10);
            const auto lastMeasure = legacy.getMeasure(finalPage.measures.back().id);
            require(stillSaved.data.notes.size() == 2 &&
                    stillSaved.data.notes[0].notation == "E3" &&
                    stillSaved.data.notes[1].notation == "C" &&
                    lastMeasure.data.notes.size() == chordOnly.notes.size() &&
                    lastMeasure.data.notes[0].notation == "C",
                    "legacy saved notes are unchanged after compatible writes");
        }

        std::remove(path.c_str());
        std::remove((path + "-wal").c_str());
        std::remove((path + "-shm").c_str());
    }
}

void newDatabaseUsesHummingbirdKeyLabels()
{
    const std::string path = "new_key_label_score_test.sqlite";
    std::remove(path.c_str());
    {
        const NotationCapabilities capabilities{{}, {"E3", "C7"}, {"normal"}};
        ScoreStream stream(path, capabilities);
    }

    sqlite3* db = nullptr;
    require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open fresh database");
    sqlite3_stmt* statement = nullptr;
    require(sqlite3_prepare_v2(db, "SELECT single_note_notation FROM metadata WHERE id=1",
                               -1, &statement, nullptr) == SQLITE_OK,
            "prepare notation metadata query");
    const bool identified = sqlite3_step(statement) == SQLITE_ROW &&
        std::string(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0))) ==
            "hummingbird-key-label-v1";
    sqlite3_finalize(statement);
    sqlite3_close(db);
    require(identified, "new database atomically identifies Hummingbird key labels");
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}

void measureTimestampsArePersistedAndLegacyReadsDoNotMigrate()
{
    const std::string path = "measure_timestamps_test.sqlite";
    std::remove(path.c_str());
    const MeasureData original{"4/4", {}};
    const MeasureData updated{"4/4", {{"0/1", "3/1", "chord", "C", "strumDown"}}};
    std::string id;
    std::string createdAt;
    std::string updatedAt;
    {
        ScoreStream stream(path, {{{"C", {"strumDown"}}}, {}, {}});
        const auto inserted = stream.applyScoreBatch({AppendMeasures{{original}}}, 0).inserted.front();
        id = inserted.id;
        createdAt = inserted.createdAt;
        updatedAt = inserted.updatedAt;
        require(createdAt.size() == 24 && createdAt[4] == '-' && createdAt[10] == 'T' &&
                createdAt[23] == 'Z' && updatedAt == createdAt,
                "new measure timestamps use millisecond UTC and start equal");
        const auto listed = stream.listMeasures({}, 1).measures.front();
        require(listed.createdAt == createdAt && listed.updatedAt == updatedAt,
                "list measure returns persisted timestamps");

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        stream.applyScoreBatch({ReplaceMeasureRange{id, 1, {original}}}, stream.revision());
        require(stream.getMeasure(id).updatedAt == updatedAt,
                "unchanged measure content preserves updatedAt");
        const MeasureData changedSignature{"3/4", {}};
        stream.applyScoreBatch({ReplaceMeasureRange{id, 1, {changedSignature}}}, stream.revision());
        require(stream.getMeasure(id).updatedAt == updatedAt,
                "time signature changes alone preserve updatedAt");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        stream.applyScoreBatch({ReplaceMeasureRange{id, 1, {updated}}}, stream.revision());
        const auto changed = stream.getMeasure(id);
        require(changed.createdAt == createdAt && changed.updatedAt != updatedAt,
                "content change preserves createdAt and updates updatedAt");
        updatedAt = changed.updatedAt;
    }
    {
        ScoreStream reopened(path, {{{"C", {"strumDown"}}}, {}, {}});
        const auto persisted = reopened.getMeasure(id);
        require(persisted.createdAt == createdAt && persisted.updatedAt == updatedAt,
                "timestamps persist across reopening the score");
    }

    sqlite3* db = nullptr;
    require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open legacy timestamp fixture");
    require(sqlite3_exec(db,
        "ALTER TABLE measures DROP COLUMN updated_at;"
        "ALTER TABLE measures DROP COLUMN created_at;"
        "ALTER TABLE measures DROP COLUMN memo;"
        "UPDATE measures SET id='00000000-0000-7000-8000-000000000000';",
        nullptr, nullptr, nullptr) == SQLITE_OK, "create legacy measure schema");
    sqlite3_close(db);
    id = "00000000-0000-7000-8000-000000000000";
    {
        ScoreStream legacy(path, {{{"C", {"strumDown"}}}, {}, {}});
        const auto inferred = legacy.getMeasure(id);
        require(inferred.createdAt == "1970-01-01T00:00:00.000Z" &&
                inferred.updatedAt == inferred.createdAt && !inferred.memo,
                "legacy UUIDv7 timestamps are inferred");
        const auto listed = legacy.listMeasures({}, 1).measures.front();
        require(listed.createdAt == inferred.createdAt && listed.updatedAt == inferred.updatedAt &&
                !listed.memo,
                "legacy list returns inferred timestamps");
    }

    require(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "reopen legacy timestamp fixture");
    sqlite3_stmt* statement = nullptr;
    require(sqlite3_prepare_v2(db, "PRAGMA table_info(measures)", -1, &statement, nullptr) == SQLITE_OK,
            "prepare legacy schema inspection");
    bool hasCreatedAt = false;
    bool hasUpdatedAt = false;
    bool hasMemo = false;
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
        if (name && std::string(name) == "created_at") hasCreatedAt = true;
        if (name && std::string(name) == "updated_at") hasUpdatedAt = true;
        if (name && std::string(name) == "memo") hasMemo = true;
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    require(!hasCreatedAt && !hasUpdatedAt && !hasMemo,
            "legacy reads do not migrate timestamp or memo columns");

    {
        ScoreStream upgraded(path, {{{"C", {"strumDown"}}}, {}, {}});
        upgraded.applyScoreBatch({ReplaceMeasureRange{id, 1, {original}}}, upgraded.revision(), {},
                                  "memo added after legacy read");
        const auto changed = upgraded.getMeasure(id);
        require(changed.createdAt == "1970-01-01T00:00:00.000Z" &&
                changed.updatedAt != changed.createdAt &&
                changed.memo == "memo added after legacy read",
                "legacy writes preserve inferred creation time and persist update time and memo");
    }

    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}

void generationMemosFollowAffectedMeasureOrderAndPersist()
{
    const std::string path = "generation_memos_test.sqlite";
    std::remove(path.c_str());
    const MeasureData empty{"4/4", {}};
    std::string firstId;
    std::string lastId;
    std::string memoTargetId;
    const std::string memo = "# Prompt\nCreate a short progression.\n\n## Result\nAdded two measures.";
    {
        ScoreStream stream(path, {});
        const auto initial = stream.applyScoreBatch({AppendMeasures{{empty, empty}}}, 0);
        firstId = initial.inserted[0].id;
        lastId = initial.inserted[1].id;
        const auto batch = stream.applyScoreBatch({
            AppendMeasures{{empty}},
            InsertMeasuresBefore{firstId, {empty}},
            ReplaceMeasureRange{lastId, 1, {empty}}
        }, 1, {}, memo);
        require(batch.revision == 2 && batch.inserted.size() == 2,
                "memo batch keeps its single revision");
        const auto appendedId = batch.inserted[0].id;
        memoTargetId = batch.inserted[1].id;
        require(!batch.inserted[0].memo && batch.inserted[1].memo == memo,
                "memo targets playback-earliest affected measure, not first operation");
        const auto ordered = stream.listMeasures({}, 10).measures;
        require(ordered.size() == 4 && ordered[0].id == memoTargetId &&
                ordered[0].memo == memo && !ordered[1].memo && !ordered[2].memo &&
                ordered[3].id == appendedId && !ordered[3].memo,
                "one memo is stored on the earliest affected measure only");
        expect("MemoTargetUnavailable", [&] {
            stream.applyScoreBatch({AppendMeasures{}}, stream.revision(), {}, "orphan");
        });
        require(stream.revision() == 2 && stream.getMeasure(memoTargetId).memo == memo,
                "memo without an affected measure rolls back");
    }
    {
        ScoreStream reopened(path, {});
        const auto persisted = reopened.getMeasure(memoTargetId);
        require(persisted.memo == memo && reopened.listMeasures({}, 1).measures[0].memo == memo,
                "measure memo persists through get, list, and database reopen");
    }
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}

int main() try
{
    legacyScoreBlobsRemainReadable();
    legacySingleNotesStayUnsupported();
    newDatabaseUsesHummingbirdKeyLabels();
    measureTimestampsArePersistedAndLegacyReadsDoNotMigrate();
    generationMemosFollowAffectedMeasureOrderAndPersist();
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
        auto rev = stream.revision();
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
        auto invalidVelocity = good;
        invalidVelocity.notes[0].velocity = 0;
        expect("InvalidScore", [&] {
            stream.applyScoreBatch({AppendMeasures{{invalidVelocity}}}, rev);
        });
        invalidVelocity.notes[0].velocity = 128;
        expect("InvalidScore", [&] {
            stream.applyScoreBatch({AppendMeasures{{invalidVelocity}}}, rev);
        });
        require(stream.revision() == rev, "invalid typed velocities do not mutate the stream");
        auto correctedVelocity = good;
        correctedVelocity.notes[0].velocity = 96;
        invalidVelocity.notes[0].velocity = 0;
        stream.applyScoreBatch({
            ReplaceMeasureRange{first, 1, {invalidVelocity}},
            ReplaceMeasureRange{first, 1, {correctedVelocity}}
        }, rev);
        require(stream.getMeasure(first).data.notes[0].velocity == 96,
                "batch validates final velocity while allowing corrected intermediate state");
        rev = stream.revision();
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
