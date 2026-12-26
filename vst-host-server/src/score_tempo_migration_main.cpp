#include "score_stream.h"

#include <iomanip>
#include <iostream>
#include <string>

namespace
{
void printUsage()
{
    std::cout
        << "Usage:\n"
        << "  humming_score_tempo_migration --inspect <database>\n"
        << "  humming_score_tempo_migration --discard-legacy-tempo <database>\n"
        << "      --backup <new-backup-file> --confirm-discard-legacy-tempo\n";
}

void printInfo(const humming::LegacyTempoInfo& info)
{
    std::cout << std::fixed << std::setprecision(2)
              << "Stored default tempo: " << info.defaultBpm << " BPM\n"
              << "Legacy tempo points: " << info.tempoPointCount << '\n'
              << "Measures: " << info.measureCount << '\n'
              << "Revision: " << info.revision << '\n';
}
}

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h"))
        {
            printUsage();
            return 0;
        }
        if (argc == 3 && std::string(argv[1]) == "--inspect")
        {
            const auto info = humming::inspectLegacyTempoDatabase(argv[2]);
            printInfo(info);
            if (info.requiresMigration())
            {
                std::cout
                    << "WARNING: migration discards the stored default tempo and all legacy tempo "
                       "points without converting them to measure events. Playback speed may change; "
                       "the host starts at 120 BPM after restart. Measure IDs, order, notes and memos "
                       "are retained.\n";
            }
            else
                std::cout << "No legacy tempo values need to be discarded.\n";
            return 0;
        }

        std::string database;
        std::string backup;
        bool confirmed = false;
        bool discard = false;
        for (int i = 1; i < argc; ++i)
        {
            const std::string argument(argv[i]);
            if (argument == "--discard-legacy-tempo" && i + 1 < argc && !discard)
            {
                discard = true;
                database = argv[++i];
            }
            else if (argument == "--backup" && i + 1 < argc && backup.empty())
                backup = argv[++i];
            else if (argument == "--confirm-discard-legacy-tempo" && !confirmed)
                confirmed = true;
            else
            {
                printUsage();
                return 2;
            }
        }
        if (!discard || database.empty() || backup.empty() || !confirmed)
        {
            printUsage();
            std::cerr << "Discard requires an explicit confirmation flag and a new backup path.\n";
            return 2;
        }

        std::cout
            << "WARNING: this discards the saved default tempo and all legacy tempo points; "
               "they are not converted to measure tempo events. Existing measure IDs, order, "
               "time signatures, notes and memos are retained. Playback may use a different "
               "speed and starts at 120 BPM after restart. A verified database backup will be "
               "created before any change. The host must be stopped.\n";
        const auto result = humming::migrateLegacyTempoDatabase(database, backup, confirmed);
        if (!result.migrationApplied)
        {
            std::cout << "No legacy tempo values remained; no changes or backup were made.\n";
            printInfo(result);
            return 0;
        }
        std::cout << "Migration complete.\nBackup: " << backup << '\n';
        printInfo(result);
        return 0;
    }
    catch (const humming::ScoreError& error)
    {
        std::cerr << error.code << ": " << error.what() << '\n';
        return 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << "MigrationError: " << error.what() << '\n';
        return 1;
    }
}
