#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../include/fs_ops.h"
#include "../include/hdd_health.h"

static void put_ata_str(uint8_t *buf, int first_word, int nwords, const char *s) {
    size_t len = strlen(s);
    for (int k = 0; k < nwords; k++) {
        uint8_t c0 = (2 * k < (int)len) ? (uint8_t)s[2 * k] : ' ';
        uint8_t c1 = (2 * k + 1 < (int)len) ? (uint8_t)s[2 * k + 1] : ' ';
        /* Raw little-endian word: low byte = second char, high byte = first char */
        buf[(first_word + k) * 2]     = c1;
        buf[(first_word + k) * 2 + 1] = c0;
    }
}

static void put_smart_attr(uint8_t *smart, uint8_t *thresh, int idx,
                           uint8_t id, uint8_t val, uint8_t worst, uint8_t th, uint64_t raw) {
    uint8_t *e = smart + 2 + idx * 12;
    e[0] = id;
    e[3] = val;
    e[4] = worst;
    for (int k = 0; k < 6; k++) e[5 + k] = (uint8_t)((raw >> (8 * k)) & 0xFF);
    if (thresh) {
        uint8_t *t = thresh + 2 + idx * 12;
        t[0] = id;
        t[1] = th;
    }
}

static void test_hdd_health_parser(void) {
    uint8_t id[512], sm[512], th[512];
    memset(id, 0, sizeof(id));
    memset(sm, 0, sizeof(sm));
    memset(th, 0, sizeof(th));

    put_ata_str(id, 10, 10, "WD-WX1234567890");
    put_ata_str(id, 23, 4,  "01.01A01");
    put_ata_str(id, 27, 20, "WDC WD5000LPVX-22V0TT0");
    id[510] = 0xA5; /* raw little-endian signature */

    /* Healthy drive */
    put_smart_attr(sm, th, 0, 5,   100, 100, 10, 0);
    put_smart_attr(sm, th, 1, 9,   98,  98,  0,  1240);
    put_smart_attr(sm, th, 2, 12,  100, 100, 0,  310);
    put_smart_attr(sm, th, 3, 194, 100, 100, 0,  38);
    put_smart_attr(sm, th, 4, 197, 100, 100, 0,  0);
    put_smart_attr(sm, th, 5, 198, 100, 100, 0,  0);

    HddHealthInfo hi;
    memset(&hi, 0, sizeof(hi));
    assert(hdd_health_parse_buffers(id, sm, th, &hi) == 0);
    assert(hi.identify_ok == 1);
    assert(hi.smart_ok == 1);
    assert(strcmp(hi.model, "WDC WD5000LPVX-22V0TT0") == 0);
    assert(hi.temp_c == 38);
    assert(hi.power_on_hours == 1240);
    assert(hi.health_pct == 100);
    assert(hi.status == HDD_STATUS_OK);

    /* Failing drive with pending + reallocated sectors */
    put_smart_attr(sm, th, 0, 5,   60, 60, 10, 80);
    put_smart_attr(sm, th, 4, 197, 50, 50, 0,  24);
    memset(&hi, 0, sizeof(hi));
    assert(hdd_health_parse_buffers(id, sm, th, &hi) == 0);
    assert(hi.reallocated_sectors == 80);
    assert(hi.pending_sectors == 24);
    assert(hi.status == HDD_STATUS_FAIL);
    assert(hi.health_pct <= 40);
}

static void test_usb_speed_verdict(void) {
    int rating = -1;
    char title[64], desc[160];

    usb_speed_classify(24.5, &rating, title, sizeof(title), desc, sizeof(desc));
    assert(rating == USB_SPEED_OPTIMAL);

    usb_speed_classify(11.2, &rating, title, sizeof(title), desc, sizeof(desc));
    assert(rating == USB_SPEED_NORMAL);

    usb_speed_classify(1.4, &rating, title, sizeof(title), desc, sizeof(desc));
    assert(rating == USB_SPEED_SLOW);
}

int main(void) {
    char tid[10] = {0};
    assert(extract_ps3_title_id("Apache Air Assault [BLES00937].iso", tid) == 1);
    assert(strcmp(tid, "BLES00937") == 0);

    assert(pkg_is_same_series("Guitar Hero III PART 1.pkg", "Guitar Hero III PART 2.pkg") == 1);
    assert(pkg_is_same_series("Guitar Hero III PART 1.pkg", "PES 2018 PART 1.pkg") == 0);

    uint64_t a = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    assert(calc_percent_u64(a / 2, a) == 50);
    assert(calc_percent_u64(a, a) == 100);

    test_hdd_health_parser();
    test_usb_speed_verdict();

    printf("NASIVA_V61_HOST_TESTS_PASSED\n");
    return 0;
}
