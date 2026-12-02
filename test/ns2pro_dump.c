// Prints report 0x05 and 0x09 (with its motion block) as the firmware builds
// them for a fixed motion, one hex report per line, for test_decky_ns2pro.py.
#include <stdio.h>
#include <string.h>

#include "ns2pro.h"

int main(void) {
    ns2pro_state_t st;
    memset(&st, 0, sizeof st);
    st.motion = true;
    st.accel_g[0] = 0.25f; st.accel_g[1] = -1.0f; st.accel_g[2] = 0.5f;
    st.gyro_dps[0] = 40.0f; st.gyro_dps[1] = -75.0f; st.gyro_dps[2] = 120.0f;
    ns2pro_motion_t m;
    ns2pro_motion_reset(&m);
    uint8_t r[NS2PRO_REPORT_LEN], blk[31];
    uint32_t us = 1000;
    ns2pro_motion_block(&m, &st, us, blk);
    ns2pro_build_report05(&st, 1, us, r);
    for (int i = 0; i < NS2PRO_REPORT_LEN; i++) printf("%02x", r[i]);
    printf("\n");
    for (int step = 0; step < 50; step++) {
        us += (step & 1) ? 3750 : 5000;
        if (!ns2pro_motion_block(&m, &st, us, blk)) continue;
        ns2pro_build_report09(&st, (uint8_t)step, false, blk, r);
        for (int i = 0; i < NS2PRO_REPORT_LEN; i++) printf("%02x", r[i]);
        printf("\n");
    }
    return 0;
}
