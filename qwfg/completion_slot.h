// SPDX-License-Identifier: MIT
#pragma once
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

namespace qw {
// One submitter, one completion owner. The caller also holds Worker::busy
// from dispatch through publication. Close only after joining the submitter.
// Cancellation withdraws publication, never the obligation to drain.
template<class T> class CompletionSlot {
    std::mutex lock;
    std::condition_variable ready;
    std::optional<T> queued;
    bool closed=false,draining=false;
public:
    bool post(T&& value){
        std::lock_guard guard(lock);
        if(closed||queued||draining)return false;
        queued.emplace(std::move(value));
        ready.notify_one();
        return true;
    }
    std::optional<T> wait(){
        std::unique_lock guard(lock);
        ready.wait(guard,[&]{return closed||queued.has_value();});
        if(!queued)return {};
        draining=true;
        return std::exchange(queued,std::nullopt);
    }
    void retired(){
        std::lock_guard guard(lock);
        draining=false;
    }
    void close(){
        std::lock_guard guard(lock);
        closed=true;
        ready.notify_one();
    }
};
}
