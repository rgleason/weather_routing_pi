// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string_view>

// Keep this versioned interface in sync with xGRIB's ReadOnlyGribForecast.h.
// The descriptor and its context are valid only during the synchronous reply.
// Retain and release run in the provider module and use its own allocator.
struct ReadOnlyGribForecastLeaseV1 {
  const void* context;
  const void* module_anchor;
  void* (*retain)(const void*) noexcept;
  void (*release)(void*) noexcept;
};

constexpr int kReadOnlyGribForecastVersion = 1;
inline constexpr std::string_view kWindCoverageRequestPrefix = "wind-coverage-";
