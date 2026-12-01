#include "transport_session.h"
#include <new>

int main()
{
    for (int throwResponse = 0; throwResponse != 2; ++throwResponse)
    {
        humming::TransportSession failed, other;
        int calls = 0, closes = 0;
        failed.respond([&]() -> bool {
            ++calls;
            if (throwResponse) throw std::bad_alloc();
            return false;
        }, [&] { ++closes; throw std::bad_alloc(); });
        failed.respond([&] { ++calls; return true; }, [&] { ++closes; });
        other.respond([&] { ++calls; return true; }, [&] { ++closes; });
        if (calls != 2 || closes != 1) return 1;
    }
}
