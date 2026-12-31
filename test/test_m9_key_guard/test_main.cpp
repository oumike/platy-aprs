#include <unity.h>
#include "util/m9_key_guard.h"

void setUp() {}
void tearDown() {}

// A stale re-read of the controller's slot one poll later is the same press.
static void test_stale_reread_dropped() {
    M9KeyGuard g;
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'a', 1000));
    TEST_ASSERT_FALSE(m9KeyGuardAccept(g, 'a', 1015));
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'b', 1200));
}

// Chatter as a slow key comes up arrives about one hold time later.
static void test_chatter_dropped() {
    M9KeyGuard g;
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'h', 1000));
    TEST_ASSERT_FALSE(m9KeyGuardAccept(g, 'h', 1120));
}

// "ll" typed on purpose at a thumb-typing pace still gives two letters.
static void test_deliberate_double_kept() {
    M9KeyGuard g;
    uint32_t t = 1000;
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'h', t));
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'e', t += 540));
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'l', t += 330));
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'l', t += 180));
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 'o', t += 330));
}

// Arrows use the flat 70 ms window so quick list steps land.
static void test_arrow_steps() {
    M9KeyGuard g;
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 0xB6, 1000));
    TEST_ASSERT_FALSE(m9KeyGuardAccept(g, 0xB6, 1015));
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 0xB6, 1100));
}

// A dedicated button chattering 180 ms in is still one press.
static void test_nav_button_chatter() {
    M9KeyGuard g;
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 0x81, 1000));
    TEST_ASSERT_FALSE(m9KeyGuardAccept(g, 0x81, 1180));
    TEST_ASSERT_TRUE(m9KeyGuardAccept(g, 0x81, 1450));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_stale_reread_dropped);
    RUN_TEST(test_chatter_dropped);
    RUN_TEST(test_deliberate_double_kept);
    RUN_TEST(test_arrow_steps);
    RUN_TEST(test_nav_button_chatter);
    return UNITY_END();
}
