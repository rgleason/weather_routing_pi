// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>
#include "WaypointChoices.h"

using weather_routing::CollectWaypointChoices;

TEST(WaypointChoices, EmptyHostDoesNotAccessRouteManager) {
  EXPECT_TRUE(CollectWaypointChoices({}, [](auto) { ADD_FAILURE(); },
      [](const wxString&, RouteWaypointInfo&) { ADD_FAILURE(); return false; })
      .empty());
}

TEST(WaypointChoices, SharedPointsDuplicateNamesAndMarksKeepHostOrder) {
  wxArrayString ids;
  for (auto id : {"mark", "b", "a", "gone"}) ids.Add(id);
  wxArrayString singles;
  auto rows = CollectWaypointChoices(ids, [](auto add) {
    add({"a", "Weather Route Point 2", 51, 1, 0});
    add({"b", "Weather Route Point 2", 52, 2, 0});
    add({"a", "Weather Route Point 2", 51, 1, 0});
    add({"unlisted", "Other", 53, 3, 0});
  }, [&](const wxString& id, RouteWaypointInfo& out) {
    singles.Add(id);
    out = {id, "", 0, 0, 0};
    return id == "mark";
  });
  ASSERT_EQ(rows.size(), 3u);
  EXPECT_EQ(rows[0].guid, "mark");
  EXPECT_TRUE(rows[0].name.empty());
  EXPECT_EQ(rows[1].guid, "b");
  EXPECT_EQ(rows[1].lat, 52);
  EXPECT_EQ(rows[2].guid, "a");
  EXPECT_EQ(rows[1].name, rows[2].name);
  // wxWidgets 3.3 on MSVC imports the wxString vector specialization.
  // Avoid linking its private unchecked iterators via vector equality.
  ASSERT_EQ(singles.size(), 2u);
  EXPECT_EQ(singles[0], "mark");
  EXPECT_EQ(singles[1], "gone");
}

TEST(WaypointChoices, LargeRouteSetOnlyLooksUpStandaloneMarksIndividually) {
  wxArrayString ids;
  for (int i = 0; i < 5016; ++i) ids.Add(wxString::Format("id-%d", i));
  int calls = 0;
  auto rows = CollectWaypointChoices(ids, [&](auto add) {
    for (int i = 0; i < 5000; ++i) add({ids[i], "same", 1, 2, 0});
  }, [&](const wxString& id, RouteWaypointInfo& out) {
    ++calls;
    out = {id, "mark", 0, 0, 0};
    return true;
  });
  ASSERT_EQ(rows.size(), ids.size());
  EXPECT_EQ(calls, 16);
  for (size_t i = 0; i < ids.size(); ++i) EXPECT_EQ(rows[i].guid, ids[i]);
}

TEST(WaypointChoices, FallbackReflectsRenamesAndRemovalsBetweenReads) {
  wxArrayString ids;
  ids.Add("a");
  wxString name = "first";
  const auto read = [&] {
    return CollectWaypointChoices(ids, [](auto) {},
        [&](const wxString& id, RouteWaypointInfo& out) {
          out = {id, name, 0, 0, 0};
          return !name.empty();
        });
  };
  auto first = read();
  name = "renamed";
  auto second = read();
  name.clear();
  ASSERT_EQ(first.size(), 1u);
  ASSERT_EQ(second.size(), 1u);
  EXPECT_EQ(first.front().name, "first");
  EXPECT_EQ(second.front().name, "renamed");
  EXPECT_TRUE(read().empty());
}
