#pragma once
#include <functional>

#include "devmgr/pal/criticality.hpp"

namespace devmgr::test {

class FakeCriticalityProber final : public pal::ICriticalityProber {
   public:
    core::Result<pal::CriticalityFacts> probe() override {
        if (onProbe) onProbe();
        return next;
    }
    std::function<void()> onProbe;
    core::Result<pal::CriticalityFacts> next = pal::CriticalityFacts{};
};

}  // namespace devmgr::test
