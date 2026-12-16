# Source files of the coexistence policy's pure logic (coex_policy_logic.h),
# relative to this directory. Included by this component's CMakeLists.txt
# and by test/host/CMakeLists.txt, so that the firmware and the host tests
# build the same files.
#   COEX_POLICY_LOGIC_SRCS  every build of the logic

set(COEX_POLICY_LOGIC_SRCS
    "coex_policy_logic.c"
    "coex_policy_names.c"
    "coex_policy_decide.c"
    "coex_policy_est.c"
    "coex_policy_check.c"
    "coex_policy_tap.c"
    "coex_policy_class.c"
    "coex_policy_sm.c")
