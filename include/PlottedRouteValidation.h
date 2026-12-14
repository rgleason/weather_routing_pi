#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace weather_routing {

// Keep only values across GUI turns. Plot lists may be regenerated between
// callbacks, and a catalog update can invalidate a prefix already checked.
struct PlottedRouteValidation {
  using Clock = std::chrono::steady_clock;
  struct Point {
    double lat, lon;
    bool egress;
    bool operator==(const Point&) const = default;
  };
  struct Input {
    std::vector<Point> points;  // origin, plotted points, explicit destination
    double margin, depth;
    std::shared_ptr<const void> hazards;
    std::string identity;
    unsigned long long revision;
    double startReach = 0, endReach = 0;
    bool operator==(const Input&) const = default;
  };
  enum class Result { Pending, Rejected, Passed };

  Input input{};
  std::size_t next = 1;
  int checked = 0;
  long elapsedMs = 0;

  template<class Check, class Expired>
  Result Run(Input current, Check check, Expired expired) {
    if (current != input) {
      input = std::move(current);
      next = 1;
      checked = 0;
    }
    // Always make progress, even if another service exhausted the budget.
    while (next < input.points.size()) {
      if (!check(input.points[next - 1], input.points[next],
                 next + 1 == input.points.size()))
        return Result::Rejected;
      ++next;
      if (next < input.points.size() && expired()) return Result::Pending;
    }
    return Result::Passed;
  }
};

}  // namespace weather_routing
