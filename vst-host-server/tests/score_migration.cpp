#include "score_stream.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace humming;
namespace fs = std::filesystem;

namespace
{
struct TestDirectory
{
    fs::path path = fs::current_path() /
        ("score_migration_test_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    TestDirectory()
    {
        if (!fs::create_directory(path))
            throw std::runtime_error("could not create isolated migration fixture directory");
    }
    ~TestDirectory()
    {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<typename F>
void expect(const char* code, F action)
{
    try { action(); }
    catch (const ScoreError& error)
    {
        require(error.code == code, "unexpected migration error");
        return;
    }
    throw std::runtime_error("expected migration error");
}
}

int main()
{
    try
    {
        TestDirectory directory;
        const auto database = directory.path / "legacy.sqlite";
        const auto backup = directory.path / "backup.sqlite";
        const auto occupiedBackup = directory.path / "existing-backup.sqlite";
        std::string firstId;
        std::string secondId;
        std::string firstOrder;
        std::string secondOrder;
        std::int64_t initialRevision = 0;
        {
            const NotationCapabilities capabilities{{}, {"C4", "D4"}, {"normal"}};
            ScoreStream legacy(database.string(), capabilities);
            const auto saved = legacy.applyScoreBatch(
                {AppendMeasures{{
                    {"4/4", {{"0/1", "1/1", "singleNote", "C4", "normal"}},
                     std::vector<TempoChange>{{"2/1", 104.0}}},
                    {"3/4", {{"0/1", "1/2", "singleNote", "D4", "normal"}}}
                }}}, 0, {}, "preserve this memo");
            firstId = saved.inserted.front().id;
            secondId = saved.inserted.back().id;
            firstOrder = saved.inserted.front().orderKey;
            secondOrder = saved.inserted.back().orderKey;
            legacy.updateTempoMap(96.0, {{{firstId, "1/1"}, 88.0}}, {}, saved.revision);
            initialRevision = legacy.revision();
        }

        const auto before = inspectLegacyTempoDatabase(database.string());
        require(before.defaultBpm == 96.0 && before.tempoPointCount == 1 &&
                before.requiresMigration(),
                "inspection identifies tempo data that would be discarded");
        expect("MigrationApprovalRequired", [&] {
            migrateLegacyTempoDatabase(database.string(), backup.string(), false);
        });
        require(!fs::exists(backup), "rejected migration does not create a backup");
        expect("MigrationBackupRequired", [&] {
            migrateLegacyTempoDatabase(database.string(), "", true);
        });
        {
            std::ofstream sentinel(occupiedBackup);
            sentinel << "leave existing backups alone";
        }
        expect("BackupPathExists", [&] {
            migrateLegacyTempoDatabase(database.string(), occupiedBackup.string(), true);
        });
        {
            std::ifstream sentinel(occupiedBackup);
            const std::string value((std::istreambuf_iterator<char>(sentinel)), {});
            require(value == "leave existing backups alone",
                    "migration never overwrites an existing backup");
        }
        {
            const NotationCapabilities capabilities{{}, {"C4", "D4"}, {"normal"}};
            ScoreStream unchanged(database.string(), capabilities);
            const auto tempo = unchanged.getTempoMap();
            require(tempo.defaultBpm == 96.0 && tempo.points.size() == 1 &&
                    unchanged.revision() == initialRevision,
                    "missing approval or backup leaves legacy tempo unchanged");
        }

        const auto migrated = migrateLegacyTempoDatabase(database.string(), backup.string(), true);
        require(migrated.migrationApplied && migrated.defaultBpm == 120.0 &&
                migrated.tempoPointCount == 0 &&
                !migrated.requiresMigration() && migrated.revision == initialRevision + 1 &&
                migrated.measureCount == 2 && fs::exists(backup),
                "approved migration discards only legacy tempo data");
        {
            const NotationCapabilities capabilities{{}, {"C4", "D4"}, {"normal"}};
            ScoreStream backupCopy(backup.string(), capabilities);
            const auto savedTempo = backupCopy.getTempoMap();
            require(savedTempo.defaultBpm == 96.0 && savedTempo.points.size() == 1 &&
                    backupCopy.revision() == initialRevision &&
                    backupCopy.getMeasure(firstId).memo == "preserve this memo",
                    "backup retains the original database before migration");
        }
        {
            const NotationCapabilities capabilities{{}, {"C4", "D4"}, {"normal"}};
            ScoreStream reopened(database.string(), capabilities);
            const auto tempo = reopened.getTempoMap();
            const auto first = reopened.getMeasure(firstId);
            const auto second = reopened.getMeasure(secondId);
            const auto page = reopened.listMeasures({}, 2);
            require(tempo.defaultBpm == 120.0 && tempo.points.empty() &&
                    reopened.defaultTempo() == 120.0 &&
                    reopened.revision() == migrated.revision &&
                    first.id == firstId && first.orderKey == firstOrder &&
                    first.data.timeSignature == "4/4" &&
                    first.data.notes.size() == 1 &&
                    first.data.notes.front().notation == "C4" &&
                    first.data.tempoChanges &&
                    first.data.tempoChanges->size() == 1 &&
                    first.data.tempoChanges->front().bpm == 104.0 &&
                    first.memo == "preserve this memo" &&
                    second.id == secondId && second.orderKey == secondOrder &&
                    second.data.timeSignature == "3/4" &&
                    second.data.notes.front().notation == "D4" &&
                    page.measures.size() == 2 && page.measures[0].id == firstId &&
                    page.measures[1].id == secondId,
                    "restart keeps measures, ordering, notes and memos while resetting tempo");
        }
        std::cout << "Guarded tempo migration and restart preservation passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
