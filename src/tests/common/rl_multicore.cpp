// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include "common/settings.h"

/// Runs all tests with the multi-core renderer when EDEN_TEST_MULTICORE is set, so that effects,
/// RL-Motion and low latency can be tested together with it.
class MultiCoreRenderer final : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo&) override {
        if (std::getenv("EDEN_TEST_MULTICORE") != nullptr) {
            Settings::values.rl_multicore.SetValue(true);
        }
    }
};

CATCH_REGISTER_LISTENER(MultiCoreRenderer)
