#include <juce_core/juce_core.h>
#include <sqlite3.h>
#include <ixwebsocket/IXWebSocket.h>

#include <iostream>

int main()
{
    ix::WebSocket socket;
    socket.setUrl("ws://127.0.0.1:8765");
    if (socket.getUrl() != "ws://127.0.0.1:8765")
    {
        std::cerr << "WebSocket URL was not retained\n";
        return 1;
    }

    sqlite3* database = nullptr;
    const auto result = sqlite3_open_v2(":memory:", &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (result != SQLITE_OK || database == nullptr)
    {
        std::cerr << "SQLite open failed: " << result << '\n';
        if (database != nullptr)
            sqlite3_close(database);
        return 1;
    }
    if (sqlite3_close(database) != SQLITE_OK)
    {
        std::cerr << "SQLite close failed\n";
        return 1;
    }
    return 0;
}
