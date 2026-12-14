#pragma once
#include <cstdint>

namespace lf {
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
