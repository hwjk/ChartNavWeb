#include "tests/TestHarness.h"
#include "tests/Tests.h"

#include <cstdio>

int main() {
    runGeoTests();
    runCalibrationTests();
    runChartTests();
    runChartFolderCalibrationTests();
    runAptTests();
    runServerTests();

    std::printf("%d checks, %d failures\n", testh::checks, testh::failures);
    return testh::failures == 0 ? 0 : 1;
}
