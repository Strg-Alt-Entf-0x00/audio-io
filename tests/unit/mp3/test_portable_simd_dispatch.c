#include "../../../src/mp3/common/mpeg_layer3_simd_dispatch.h"

int main(void) {
    int registers[4] = { 1, 1, 1, 1 };
    mpeg_layer3_cpuid(0, registers);
    if (registers[0] != 0 || registers[1] != 0 ||
        registers[2] != 0 || registers[3] != 0)
        return 1;

    return mpeg_layer3_detect_simd() == MPEG_LAYER3_SIMD_SCALAR ? 0 : 2;
}
