# Agent Guidelines

## Connected-device recordings

- Hold the repository's `board` hardware lock for every serial, MCUmgr, flash, or reset operation. Discover the shell and MCUmgr ports with the repository helpers; never hardcode a `/dev/cu.usbmodem*` name.
- Before an IMU/audio calibration capture, select the null animation with `anim set none`. A complex animation can starve the capture queue and lengthen or corrupt the recording.
- Start a bounded capture with `capture start 20`. Wait until the shell prints `capture started` and `Recording ...`, then immediately tell the operator exactly `START NOW` and give the motion sequence. Do not issue the cue before device confirmation.
- For a 20-second axis capture, use: hold still for 4 seconds, roll side to side for 6 seconds, pitch up and down for 6 seconds, then hold still until completion.
- Accept a capture only after the shell reports completion and a nonzero IMU sidecar sample count. Treat dropped audio blocks, IMU retries, filesystem errors, sequence gaps, or an incomplete motion window as failures to investigate, not as harmless noise.
- Retrieve `<capture>.wav.imu.csv` through the device's supported filesystem path and analyze its timestamps, sequence continuity, stationary gravity vector, and dominant gyro axis for each instructed motion. Do not claim an axis mapping or root cause from visual behavior alone.
- Keep the hardware lock until the serial session is closed. Release it promptly after all device operations finish.
