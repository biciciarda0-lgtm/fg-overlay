#pragma once
#include <cstdint>
#include <chrono>

namespace lf {
// Rust passes only remaining time. The clocks need no shared epoch.
// No sleeping: optional work that lost its margin while acquiring the
// immediate context must leave the reserved slot for the real frame.
struct HostDeadline {
    using Clock=std::chrono::steady_clock;
    Clock::time_point end;
    explicit HostDeadline(uint32_t us,Clock::time_point start=Clock::now())
        :end(start+std::chrono::microseconds(us)){}
    bool expired(Clock::time_point now=Clock::now()) const {return now>=end;}
};

// Valid only until a successful/terminal Present or overlay reset.
// The id identifies a scheduled presentation, not a recyclable texture.
struct PresentTicket {
    bool prepared = false;
    std::uint64_t last = 0;
    bool needs_copy(std::uint64_t id) const {return !prepared || last != id;}
    void copied(std::uint64_t id){last=id;prepared=true;}
    void invalidate(){prepared=false;}
};
}
