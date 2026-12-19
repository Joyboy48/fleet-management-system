#include "api/json_views.h"

#include <gtest/gtest.h>

using namespace std::chrono;

TEST(JsonViews, Iso8601HasMillisecondsInUtc) {
    const system_clock::time_point epoch{};
    EXPECT_EQ(iso8601(epoch), "1970-01-01T00:00:00.000Z");
    EXPECT_EQ(iso8601(epoch + milliseconds(418)), "1970-01-01T00:00:00.418Z");
    EXPECT_EQ(iso8601(epoch + hours(24) + seconds(61) + milliseconds(7)), "1970-01-02T00:01:01.007Z");
    // Rounds down, also before the epoch, so the seconds never disagree.
    EXPECT_EQ(iso8601(epoch - milliseconds(1)), "1969-12-31T23:59:59.999Z");
}
