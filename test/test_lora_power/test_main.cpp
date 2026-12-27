#include <unity.h>
#include "util/lora_power.h"

void setUp() {}
void tearDown() {}

static void test_standard_uses_configured() {
    TEST_ASSERT_EQUAL_INT(20, loraChipDbm(20, false, true));
    TEST_ASSERT_EQUAL_INT(20, loraOutputDbm(20, false));
}

static void test_1w_low() {
    TEST_ASSERT_EQUAL_INT(14, loraChipDbm(20, true, false));
    TEST_ASSERT_EQUAL_INT(22, loraOutputDbm(14, true));
}

static void test_1w_high() {
    TEST_ASSERT_EQUAL_INT(22, loraChipDbm(5, true, true));
    TEST_ASSERT_EQUAL_INT(30, loraOutputDbm(22, true));
}

static void test_1w_ignores_configured_power() {
    TEST_ASSERT_EQUAL_INT(14, loraChipDbm(22, true, false));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_standard_uses_configured);
    RUN_TEST(test_1w_low);
    RUN_TEST(test_1w_high);
    RUN_TEST(test_1w_ignores_configured_power);
    return UNITY_END();
}
