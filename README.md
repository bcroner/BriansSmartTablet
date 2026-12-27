# BriansSmartTablet

**240Hz Active Stylus Digitizer Engine & USB-C Desktop Convergence Shell**

`BriansSmartTablet` combines a 4,096-level pressure/tilt active stylus processor with hardware palm rejection and seamless convergence across **Handheld Touch**, **Magnetic Keyboard**, and **USB-C 4K External Desktop** modes—serving as a portable creative canvas for [BriansAssetGenerator](https://github.com), [BriansFlix](https://github.com), and [GenerativeGaming](https://github.com).

## Build & Verify

```bash
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build . -j
./brians_smarttablet --self-test
```
