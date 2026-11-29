#include <juce_core/juce_core.h>
#include <sqlite3.h>
#include <ixwebsocket/IXWebSocket.h>

#include <cassert>
#include <string>

int main()
{
    ix::WebSocket socket;
    socket.setUrl("ws://127.0.0.1:8765");
    assert(socket.getUrl() == "ws://127.0.0.1:8765");

    sqlite3* database = nullptr;
    assert(sqlite3_open_v2(":memory:", &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    assert(database != nullptr);
    sqlite3_close(database);
    return 0;
}


