#pragma once

namespace humming
{
class TransportSession
{
public:
    template<class Respond, class Close>
    void respond(Respond&& respond, Close&& close) noexcept
    {
        if (failed_) return;
        try { if (respond()) return; } catch (...) {}
        failed_ = true;
        try { close(); } catch (...) {}
    }

private:
    bool failed_ = false;
};
}
