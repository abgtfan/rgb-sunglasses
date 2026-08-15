# IMU Coordinate Frame (Proto0)

Proto0 carries a **Bosch BMI270** 6-axis IMU (3-axis accelerometer + 3-axis
gyroscope) on SPI. See `fw/docs/proto0-board-pinout.md` for its pin assignments
and `fw/src/imu/imu.cpp` for the driver integration (samples both accel and gyro
at 25 Hz off the BMI270 data-ready interrupt).

## The frame is the raw chip frame

The BMI270 devicetree node
(`fw/boards/others/rgb_sunglasses_proto0/rgb_sunglasses_proto0_nrf5340_cpuapp_common.dts`)
has **no `mount-matrix` and no rotation** applied. The firmware therefore
consumes the sensor's axes **exactly as the part is soldered on the board** —
`accel[0]`/`gyro[0]` is the chip's physical +X, and so on. There is no software
remap anywhere in the pipeline. **Stationary-pose hardware captures are the
authoritative description of what each axis means on the wearer's head.** If a
future board revision rotates the part, either add a `mount-matrix` to the
devicetree or update this document and its images.

## Axes as worn

> **Hardware-capture correction:** a stationary capture with proto0 worn
> normally measured approximately +9.9 m/s^2 on raw Z, with raw X and Y near
> zero. Therefore raw **+Z**, not raw +X, points toward the crown. The annotated
> photos below and their original X/Z labels predate that capture and must not
> be used as calibration evidence. Raw Y is currently interpreted as the
> display-horizontal axis; its polarity still requires an on-device tilt check.

Coordinates are given for the glasses **worn normally, head upright and level**.

| Axis | Current physical interpretation | Verification |
| --- | --- | --- |
| **+X** (red) | normal to the display plane | Inferred; polarity not yet bench-verified |
| **+Y** (green) | toward the wearer's left | Pending on-device tilt confirmation |
| **+Z** (blue) | toward the crown / straight up | Verified by stationary worn capture |

This is a **right-handed** triad (X × Y = Z). Gyro output for each axis is the
angular rate about the corresponding accelerometer axis, positive per the
right-hand rule. The gyro and raw Y polarities have not been bench-verified.
Confirm them on-device before relying on a specific sign.

### Annotated views (stale axis labels)

These historical annotations have not yet been regenerated after the worn-pose
capture disproved their X/Z labeling. They remain useful only as mechanical
views of the board. In every photo the original triad is drawn: red = X, green
= Y, blue = Z. The
**straight** arrow(s) lie in the image plane; the **curved** arrow is the axis
pointing roughly along the camera direction (toward or away from the viewer),
drawn as an arc because it would otherwise be foreshortened to a dot.

Front — facing the wearer:

![Front view of the glasses worn, IMU axes annotated](images/imu/Front-annotated.jpg)

Back — behind the wearer, showing the rear electronics module:

![Back view of the glasses worn, IMU axes annotated](images/imu/Back-annotated.jpg)

Left side of the wearer:

![Left-side view of the glasses worn, IMU axes annotated](images/imu/Left-annotated.jpg)

Right side of the wearer:

![Right-side view of the glasses worn, IMU axes annotated](images/imu/Right-annotated.jpg)

Top-down — looking down at the crown, eyes at the bottom of the frame pointing at
the floor:

![Top-down view of the head, IMU axes annotated](images/imu/Top-down-annotated.jpg)

Top-up — the same top view with the head tipped back the other way:

![Top-up view of the head, IMU axes annotated](images/imu/Top-up-annotated.jpg)
