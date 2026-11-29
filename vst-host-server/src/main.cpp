#include <juce_core/juce_core.h>
#include <sqlite3.h>
#include <ixwebsocket/IXWebSocket.h>

#include <iostream>

int main()
{
    ix::WebSocket socket;
    socket.setUrl("ws://127.0.0.1:8765");

    sqlite3* database = nullptr;
    const auto result = sqlite3_open_v2(":memory:", &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (result != SQLITE_OK)
    {
        std::cerr << "SQLite bootstrap failed: " << result << '\n';
        if (database != nullptr)
            sqlite3_close(database);
        return 1;
    }

    sqlite3_close(database);
    std::cout << "humming_stream_server bootstrap ready" << std::endl;
    return 0;
}


