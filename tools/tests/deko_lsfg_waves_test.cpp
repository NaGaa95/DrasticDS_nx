// SPDX-License-Identifier: GPL-3.0-or-later
// Verifies that wave-scheduled compute dispatches preserve exact per-dispatch
// input versions and final image writers across every graph configuration/phase.
#include <lsfg/backend/schedule.hpp>
#include <lsfg/backend/waves.hpp>
#include <cstdio>
#include <string>
#include <utility>

namespace graph = lsfg::graph;
namespace waves = lsfg::backend::waves;

int main() {
  int failures = 0;
  const auto fail = [&](const std::string &msg) {
    std::printf("FAIL: %s\n", msg.c_str());
    ++failures;
  };
  for (bool performance : {true, false}) {
    for (uint32_t generated : {1u, 2u, 3u}) {
      for (uint32_t flow : {1u, 2u, 4u}) {
        graph::Config config;
        config.performance = performance;
        config.generated_frames = generated;
        config.flow_denominator = flow;
        graph::Graph g;
        const std::string name = std::string(performance ? "perf" : "qual") +
            " x" + std::to_string(generated + 1) + " 1/" + std::to_string(flow);
        if (!lsfg::succeeded(graph::build(config, g))) {
          fail(name + ": graph::build failed");
          continue;
        }
        lsfg::backend::Schedule schedule;
        if (!lsfg::succeeded(lsfg::backend::schedule(g, schedule)) || schedule.cycle == 0) {
          fail(name + ": backend::schedule failed");
          continue;
        }
        uint32_t max_plain = 0, max_waves = 0;
        for (uint32_t phase = 0; phase < schedule.cycle; ++phase) {
          std::vector<waves::Step> plain, ordered;
          if (!waves::graph_order(g, phase, plain) || !waves::build(g, phase, ordered)) {
            fail(name + ": phase " + std::to_string(phase) + " failed");
            continue;
          }
          if (!waves::same_result(g, phase, plain, false))
            fail(name + ": plain graph order failed self-check");
          if (!waves::same_result(g, phase, ordered, true))
            fail(name + ": waves differ from graph order at phase " + std::to_string(phase));
          if (waves::waits(ordered) > waves::waits(plain))
            fail(name + ": waves have more waits than graph order");
          if (ordered.empty() || ordered.front().wait)
            fail(name + ": unexpected wait before first dispatch");
          max_plain = std::max(max_plain, waves::waits(plain));
          max_waves = std::max(max_waves, waves::waits(ordered));
        }
        std::printf("%-18s %3zu dispatches, cycle %u: %u -> %u waits\n",
            name.c_str(), g.dispatches.size(), schedule.cycle, max_plain, max_waves);
        // Negative checks: removing a barrier or swapping dependent dispatches must fail.
        std::vector<waves::Step> ordered;
        (void)waves::build(g, 0, ordered);
        for (size_t i = 1; i < ordered.size(); ++i) {
          if (ordered[i].wait) {
            auto broken = ordered;
            broken[i].wait = broken[i].invalidate = false;
            if (waves::same_result(g, 0, broken))
              fail(name + ": missing barrier went undetected");
            break;
          }
        }
        std::vector<waves::Step> swapped;
        (void)waves::graph_order(g, 0, swapped);
        std::swap(swapped[0].dispatch, swapped[1].dispatch);
        for (auto &s : swapped) s.wait = s.invalidate = true;
        swapped[0].wait = swapped[0].invalidate = false;
        if (waves::same_result(g, 0, swapped))
          fail(name + ": swapped dependent dispatches went undetected");
      }
    }
  }
  // Truncated binding table must be rejected cleanly.
  {
    graph::Config config;
    config.performance = true;
    graph::Graph g;
    (void)graph::build(config, g);
    g.bindings.resize(g.bindings.size() / 2);
    std::vector<waves::Step> steps;
    if (waves::build(g, 0, steps) || !steps.empty())
      fail("truncated graph accepted by waves::build");
  }
  if (failures) return 1;
  std::printf("deko_lsfg_waves_test: OK\n");
  return 0;
}
