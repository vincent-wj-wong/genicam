# SDK distribution

## Package contents

- The `development` archive contains the SDK's `include/genicam/` headers,
  static libraries, and CMake configuration. Select `genicam::host` or
  `genicam::camera` with `find_package(genicam CONFIG REQUIRED COMPONENTS host)`
  or `COMPONENTS camera`. Set `CMAKE_PREFIX_PATH` to the extracted SDK root.
  Host applications also need Expat and zlib development packages for their
  target toolchain. On Debian and Ubuntu, use `libexpat1-dev` and `zlib1g-dev`.
  Build with `GC_BUILD_FWUPDATE=ON` to include the firmware update library.
  Applications select `COMPONENTS fwupdate` and link `genicam::fwupdate`.
  The component requires PCRE2 8-bit for the target toolchain.
  Build with `GC_BUILD_U3V_HOST=ON` to add the libusb transport to
  `genicam::host` and to the optional Producer on Linux and Windows.
  Supply libusb 1.0.22 or later for the target toolchain as a CMake
  package or through pkg-config. `GC_BUILD_U3V_CAMERA=ON` adds the Linux
  FunctionFS backend to `genicam::camera`.
- The `runtime` archive contains `genicam-gentl.cti` for the target platform.
  Find it under `lib/gentl/` on Linux or `bin/gentl/` on Windows with the
  default install layout. Load it directly in the GenTL Consumer, or add its
  directory to `GENICAM_GENTL64_PATH` for 64-bit automatic discovery. Use a
  Consumer with the same architecture as the Producer.

If the Producer was built with shared Expat, zlib or libusb, install the matching
runtime libraries on the target system. On Debian and Ubuntu, the usual
packages are `libexpat1` and `zlib1g`. The static dependency release embeds
Expat and zlib in the Producer. Windows MinGW builds also link the GCC runtime
statically into the Producer.

## GenTL header for C and C++ builds

Use the official GenTL 1.6 header to compile a GenTL Consumer or build the
Producer from source. Extract `GenTL.h` and add its directory to the Consumer's
compiler include path. For the SDK Producer, set `GC_GENTL_INCLUDE_DIR` to that
directory. The extracted header has SHA-256
`5b656a413f4cdc347e80494b87f94b09ac925e391a9022edb7f028d996e35e4e`.
[EMVA GenTL 1.6 header archive](https://www.emva.org/wp-content/uploads/GenTL_v1_6.zip)

Use `genicam/gendc.h` for GenDC, `genicam/pfnc.h` for pixel formats and
layout, and `genicam/sfnc.h` for standard feature metadata. The development
package also ships the EMVA compatibility header `genicam/standard/PFNC.h`
with its original copyright and permission notice. EMVA provides the
separate C++ GenDC reference header. [EMVA reference downloads](https://www.emva.org/standards-technology/genicam/genicam-downloads-archive/)

## Build packages

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release \
  -DGC_BUILD_GENTL=ON -DGC_GENTL_INCLUDE_DIR=/path/to/gentl-header
cmake --build build-release --config Release
cpack --config build-release/CPackConfig.cmake -C Release -B build-packages
```

CPack produces a development archive and, when the Producer is enabled, a
runtime archive. Windows archives use ZIP and other platforms use TGZ.
CPack writes a SHA-256 checksum alongside each archive. For a staged install,
use `cmake --install build-release --prefix <path> --component development`
or `--component runtime`.

For a release with static Expat and zlib, configure `EXPAT_LIBRARY` and
`ZLIB_LIBRARY` with the target's static archives. Linux archives must be
built as position-independent code for linkage into the Producer. On
Windows, add `XML_STATIC` when the Expat target does not already define it.
Pass the runtime's third-party notices file as `GC_GENTL_RUNTIME_NOTICE`.
The notices are installed alongside this guide as `THIRD_PARTY_NOTICES.txt`.
Use a toolchain for the target platform and architecture.
