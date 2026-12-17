// SPDX-License-Identifier: GPL-3.0-or-later
// util/launcher_layout: telling Launcher's partition table from ours.
#include <unity.h>

#include "util/launcher_layout.h"

void setUp() {}
void tearDown() {}

// partitions_16mb.csv: ota_0 + ota_1, no factory or test app.
static void test_own_table_is_not_launcher() {
    const AppSlot apps[] = {{0x10000, 0x10}, {0x610000, 0x11}};
    TEST_ASSERT_FALSE(launcherHosted(apps, 2, 0x10000));
    TEST_ASSERT_FALSE(launcherHosted(apps, 2, 0x610000));
}

// Launcher's 16 MB table: Launcher in a test app at 0x10000, us in an OTA slot.
static void test_launcher_test_app() {
    const AppSlot apps[] = {{0x10000, 0x20}, {0x1A0000, 0x10}};
    TEST_ASSERT_TRUE(launcherHosted(apps, 2, 0x1A0000));
}

// Launcher's P4 table keeps Launcher in a factory app.
static void test_launcher_factory_app() {
    const AppSlot apps[] = {{0x10000, 0x00}, {0x230000, 0x10}, {0x800000, 0x11}};
    TEST_ASSERT_TRUE(launcherHosted(apps, 3, 0x800000));
}

// A plain factory-app table running from its factory app is not Launcher.
static void test_running_from_factory() {
    const AppSlot apps[] = {{0x10000, 0x00}};
    TEST_ASSERT_FALSE(launcherHosted(apps, 1, 0x10000));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_own_table_is_not_launcher);
    RUN_TEST(test_launcher_test_app);
    RUN_TEST(test_launcher_factory_app);
    RUN_TEST(test_running_from_factory);
    return UNITY_END();
}
