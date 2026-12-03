# USB3 Vision baseline

The SDK exposes USB discovery and open through `genicam/u3v/host.h`. Use
the normal GenApi and stream APIs once the device is open. The optional
GenTL Producer publishes the `usb3vision` interface and uses the same USB
transport. The Linux Camera backend accepts XML, register callbacks and
frame buffers through the Camera SDK.

The implemented profile uses USB3 Vision 1.0-era control and image
framing, plus the GenCP 1.3.1 ReadMem and WriteMem packet definitions.
It covers one image stream. A SuperSpeed link and A3 compliance require
separate verification. Event streaming, USB GenDC, and production GUID
descriptors are pending. Stock FunctionFS in the tested kernel rejects
the USB3 Vision Device Info descriptor, so the demo supplies the
standard control and stream interface descriptors and ordinary USB
identity strings. Some consumers require the Device Info descriptor.

[A3 USB3 Vision specification](https://www.automate.org/vision/vision-standards/usb3-vision-standard) ·
[EMVA GenCP 1.3.1](https://www.emva.org/wp-content/uploads/GenICam_GenCP_1.3.1.pdf) ·
[Linux FunctionFS](https://docs.kernel.org/usb/functionfs.html)

## Source layout

USB3 Vision uses the same role directories as GigE Vision. Each protocol
has a common filename across `wire/`, `host/`, and `camera/`.

| Protocol | Files | Responsibility |
| --- | --- | --- |
| Control (GenCP over USB) | `u3vcp.c`, `wire/u3vcp.h` | Bootstrap registers, device XML, and GenCP requests and acknowledgments. |
| Streaming | `u3vsp.c`, `wire/u3vsp.h` | SIRM, transfer plans, and image leader, payload, and trailer handling. |
| Device events | `u3vep.*` when implemented | USB3 Vision device event channel. |

`wire/` holds the shared packet codecs and USB interface identifiers.
`host/usb.c` handles USB enumeration and libusb bulk I/O.
`camera/device.c` manages the Camera backend lifetime.
`camera/usb_functionfs.c` provides the Linux USB device backend through
`camera/usb.h`. It sets up the USB3 Vision endpoints, assembles commands
from USB transfers, and handles FunctionFS I/O. It uses the generic
timing helpers in `src/osal/`.

## Platform support

| SDK role | Linux | Windows |
| --- | --- | --- |
| GigE Vision Host and Camera | Built and tested | x64 cross-build verified |
| USB3 Vision Host and GenTL | Built and tested | x64 cross-build verified. Native USB capture and Producer loading require a runtime test. |
| USB3 Vision Camera | FunctionFS with a USB Device Controller (UDC) | Pending a backend for the target USB function controller and device-side driver. |

Windows Host uses libusb with a compatible driver on the camera
interfaces, such as WinUSB. USB device mode uses the hardware's
function controller and its device-side driver.
[Microsoft WinUSB](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-architecture) ·
[Microsoft USB device-side drivers](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-device-side-drivers-in-windows)

## Host

Install libusb 1.0.22 or later for the target toolchain and enable the
optional transport. The build accepts a libusb CMake package or
`libusb-1.0.pc` through pkg-config.

```sh
cmake -S . -B build-u3v -DGC_BUILD_U3V_HOST=ON
cmake --build build-u3v
./build-u3v/genicam-u3v-control --list
./build-u3v/genicam-u3v-control --capture u3v:3.2 20
```

Use an ID from `--list`. The ID identifies a USB topology location on the
host. For GenTL, also enable `GC_BUILD_GENTL` with the official GenTL
header, then run `genicam-gentl-control usb3vision DEVICE_ID 1200`.
The host user needs access to the enumerated USB device node.

## Camera

Build the Camera demo for the board's Linux toolchain with
`-DGC_BUILD_HOST=OFF -DGC_BUILD_U3V_CAMERA=ON`. Deploy
`genicam-u3v-server` and [u3v.xml](../demo/camera/u3v.xml) to the board.

Use configfs to create a dedicated gadget with device class, subclass,
and protocol `0xef`, `0x02`, and `0x01`. Set the test or product VID/PID
and identity strings for your device. Create a FunctionFS instance such
as `ffs.u3v` and mount it as shown below. The process needs access to
the FunctionFS endpoints.

```sh
mount -t functionfs u3v /path/to/functionfs
./genicam-u3v-server /path/to/functionfs ./u3v.xml
```

After the server reports readiness, link `ffs.u3v` into the gadget
configuration and bind its UDC. When switching from ADB, run the setup
over Ethernet or serial and keep the original gadget available for
rebinding. Stop the capture client before stopping the server and
restoring the original UDC binding.

## Streaming performance

The libusb Host reuses up to eight bulk transfers to receive a frame.
Full payload segments go directly into the caller's buffer. The stream
allocates scratch space for frame metadata and an aligned tail at start.
An undersized buffer uses a reusable discard area and consumes the rest
of the frame so that the next receive can stay in sync. Stopping a stream
cancels its USB reads. Receive drains completion callbacks before
returning the caller's buffer.

The Camera waits for FunctionFS events, GenCP input completion, and
queued frames in one poll. The USB endpoint uses one outstanding write
at a time. For padded transfers it sends the payload and a preallocated
zero buffer in one vectored write. The demo schedules its next image
using the frame deadline.

A local libusb simulation counted three sequential waits before the
change and one submitted batch after it for a 76,800-byte frame. A frame
of 8 MiB plus 4 KiB went from eleven sequential waits to two batches.
Both runs used the same number of transfers per frame. These counts
describe SDK submission and waiting behavior. USB bandwidth, latency,
and CPU use on physical hardware remain to be measured.

## Tested board

The UNI-T UTI591A RV1126B-P AMP board uses `21500000.usb`. Its running
device tree selects `usb2-phy` and `maximum-speed = "high-speed"`. The
same cable and port enumerated both the ADB function and the test
camera at 480 Mbit/s. The SDK captured 320 × 240 Mono8 frames and the
GenTL demo wrote exposure and received a frame. Aravis discovered the
camera and read and wrote features. The simulated Camera test covers the
transfer configuration used by Aravis. Aravis image capture still needs
a hardware retest.

The demo publishes a synthetic image from its own process. A production
application supplies real images with `gc_camera_submit_frame()`.
