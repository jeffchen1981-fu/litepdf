#pragma once

// Friend of core::SearchSession: reaches its private test seams. Shared by
// test_search_session.cpp and test_selection_extractor.cpp (#258 ruling 9), so
// both files see one definition of the friend.

#include "core/SearchSession.hpp"

#include <chrono>
#include <functional>
#include <mutex>
#include <utility>

namespace litepdf::core {

struct SearchSessionTestAccess {
    static void set_after_reset_hook(SearchSession& s, std::function<void()> hook) {
        s.set_after_reset_hook(std::move(hook));
    }

    // #258: the extractor's three hooks (at_delay, before_build, after_build).
    // On a real ThreadPoolDispatcher, install them before start_extraction.
    static void set_extraction_hooks(SearchSession& s, SearchSession::ExtractionTestHooks h) {
        s.set_extraction_hooks(std::move(h));
    }

    // #258 D16: overrides the delay the session copied from the environment.
    static void set_extraction_delay(SearchSession& s, std::chrono::milliseconds d) {
        s.set_extraction_delay(d);
    }

    static std::mutex& scan_mutex(SearchSession& s) { return s.scan_mutex_for_test(); }
};

}  // namespace litepdf::core
