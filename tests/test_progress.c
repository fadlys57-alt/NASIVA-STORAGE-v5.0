#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../include/fs_ops.h"

int main(void) {
    char tid[10] = {0};
    assert(extract_ps3_title_id("Apache Air Assault [BLES00937].iso", tid) == 1);
    assert(strcmp(tid, "BLES00937") == 0);

    assert(pkg_is_same_series("Guitar Hero III PART 1.pkg", "Guitar Hero III PART 2.pkg") == 1);
    assert(pkg_is_same_series("Guitar Hero III PART 1.pkg", "PES 2018 PART 1.pkg") == 0);

    uint64_t a = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    assert(calc_percent_u64(a / 2, a) == 50);
    assert(calc_percent_u64(a, a) == 100);
    printf("V42_HOST_TEST_PASSED\n");
    return 0;
}
