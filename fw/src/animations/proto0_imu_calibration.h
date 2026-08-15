#pragma once

#include <array>
#include <cstdint>

namespace proto0_imu_calibration {

struct GuestFrame {
    std::array<int32_t, 3> accelMilli;
    std::array<int32_t, 3> gyroMilli;
};

/* RGBX v2 exposes IMU axes in the worn display frame:
 *   [0] normal to the display, [1] toward the wearer's left, [2] toward the crown.
 *
 * A mounted-device capture established the proto0 compute-pack sensor order:
 * sensor Z is display-normal (roll gyro), sensor Y is display-left (pitch gyro),
 * and sensor X points toward the crown (stationary gravity). Keep this transform
 * at the host boundary so every guest receives the same physical frame. */
constexpr GuestFrame fromSensorAxes(int32_t accelX, int32_t accelY, int32_t accelZ,
                                    int32_t gyroX, int32_t gyroY, int32_t gyroZ) {
    return {
        .accelMilli = {accelZ, accelY, accelX},
        .gyroMilli = {gyroZ, gyroY, gyroX},
    };
}

}  // namespace proto0_imu_calibration
