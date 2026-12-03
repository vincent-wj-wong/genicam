# GenICam

C11 SDK for host applications and camera devices. Both roles share the
GVCP and GVSP codecs, image layout, frame queues, and platform services.
The demos add synthetic camera registers, a grayscale image source, and
image file output.

See [implementation status](docs/implementation-status.md) for completed
features, verification results, and the remaining work.

## Build and run

CMake 3.16 or newer is required. The Host SDK uses Expat and zlib. On Debian
and Ubuntu the development packages are `libexpat1-dev` and `zlib1g-dev`. On Windows, supply
Expat and zlib for the selected compiler through the CMake toolchain or
`CMAKE_PREFIX_PATH`. For a static Windows Expat build, use `XML_STATIC` if
the dependency target does not already define it.

```sh
cmake -S . -B build
cmake --build build --config Release
(cd build && ctest -C Release --output-on-failure)
```

Start the camera and controller in two terminals.

```sh
./build/genicam-server 127.0.0.1 3956
```

```sh
./build/genicam-control 127.0.0.1 3956 10 capture.pgm
```

Single-configuration builds put the executables directly in `build`.
Multi-configuration builds place them in the selected configuration directory,
such as `build/Release`. Use `Ctrl+C` to stop the camera.

To exercise GenDC over GVSP, enable it in both demos.

```sh
./build/genicam-server --gendc 127.0.0.1 3956
./build/genicam-control --gendc 127.0.0.1 3956 10 capture-gendc.pgm
```

The server flag exposes GenDC support. The controller selects
`GenDCStreamingMode=On` for capture and restores the previous mode on exit.
The camera publishes the standard mode, status, descriptor, and flow table
in its editable XML.

```sh
./build/genicam-control --get 127.0.0.1 GenDCDescriptor
./build/genicam-control --get 127.0.0.1 GenDCFlowMappingTable
```

Set `gc_gige_camera_options.gendc_max_size` to advertise the GenDC
capability and the maximum channel payload. Set `gc_gige_options.enable_gendc`
to enable the capability before starting reception. Submit a final GenDC
container using `GC_PAYLOAD_GENDC` and a transmit buffer that stays valid
until the completion callback. Allocate receive buffers for the device's
maximum payload and use `gc_gendc_open()` on the received frames.
Use `gc_gendc_encode_image_prefetch()` to build a descriptor from image
geometry. To publish it, set the GigE descriptor address and size and
serve the bytes through the camera's register read callback. Keep the
descriptor fixed while streaming. Use `gc_feature_get_register()` to
read byte-array features from a node map.

Both SDKs link the [GenDC 1.2 container and Flow Mapping Table codecs](src/gendc)
in `genicam::common`. Use `gc_gendc_encode_flow_table()` to write the table and
`gc_gendc_flow_table_open()` and `gc_gendc_flow_size()` to inspect it.
[Camera packet generation](src/transport/gige/camera/gvsp_gendc.c) and
[Host packet assembly](src/transport/gige/host/gvsp_gendc.c) belong to GigE
Vision. [Composite buffer and segment mapping](src/gentl/composite.c)
belongs to GenTL.

### Camera XML and parameter reads

The server loads [demo/camera/camera.xml](demo/camera/camera.xml) at startup and serves it
through GVCP. Edit the XML and restart the server to publish your changes.
The register addresses and types must match the demo's register callbacks.
Use `genicam-server --xml path/to/camera.xml` to load a different file.
CMake also places a copy of `camera.xml` next to the executable for use
when the source tree is unavailable.

```sh
./build/genicam-control --list 127.0.0.1
./build/genicam-control --get 127.0.0.1 ExposureTime
./build/genicam-control --get 127.0.0.1 PixelFormat
```

`--list` shows supported node names and types from the remote XML.
`--get` reads the current value from the device in monitor mode.
Both commands accept a custom UDP port as the final argument.

### Discovery with Aravis

For a viewer on the server host, start `genicam-server` and refresh the
device list. The demo advertises `127.0.0.1` and answers discovery from
the loopback subnet. For a viewer on another computer, start the server
with the local IPv4 address on their shared subnet. The demo reads the
subnet mask from that interface.

```sh
./build/genicam-server 192.168.1.10 3956
```

Replace the example address with your server's LAN address. Keep the default
GVCP port `3956` for standard broadcast discovery. To check discovery with
Aravis on the controller host, run `arv-tool-0.8` without a command.
`genicam-control --discover <local-ip>` can also check a selected interface.

Install the static library and public headers with
`cmake --install build --prefix <prefix>`. Link the role you need.

| SDK | Build switch | Installed CMake target |
| --- | --- | --- |
| Host | `GC_BUILD_HOST` | `genicam::host` |
| Firmware updater | `GC_BUILD_FWUPDATE` | `genicam::fwupdate` |
| Camera | `GC_BUILD_CAMERA` | `genicam::camera` |
| Shared | Included in either build | `genicam::common` |

Set `GC_BUILD_HOST=OFF` for a Camera-only build that uses neither Expat nor
zlib. Set `GC_BUILD_CAMERA=OFF` for a Host-only build. Use
`find_package(genicam CONFIG REQUIRED COMPONENTS camera)` for a Camera
application or replace `camera` with `host` for a Host application.
Existing applications can still link `genicam::genicam` or `libgenicam.a`.
Set `GC_BUILD_DEMOS=OFF` and `BUILD_TESTING=OFF` for a library-only build.

CPack assembles the development and GenTL runtime archives. See the
[distribution guide](docs/distribution.md) for package contents, dependencies,
and the official GenTL header.

### Firmware updates

Enable the Host FWUpdate module with the PCRE2 8-bit development library
(`libpcre2-dev` on Debian and Ubuntu).

```sh
cmake -S . -B build-fwupdate -DGC_BUILD_FWUPDATE=ON
cmake --build build-fwupdate
ctest --test-dir build-fwupdate --output-on-failure
```

The demo lists the updates in an unsigned GUF and checks their conditions
against a GigE Vision camera. Use `--apply INDEX` to run a selected procedure.

```sh
./build-fwupdate/genicam-fwupdate 192.168.1.10 update.guf
./build-fwupdate/genicam-fwupdate 192.168.1.10 update.guf --apply 0
```

Include `<genicam/fwupdate.h>` and link `genicam::fwupdate` in a Host
application. Open the GUF with `gc_fwupdate_open()`, inspect applicable
updates with `gc_fwupdate_matches()`, and run a selected update with
`gc_fwupdate_apply()`. The caller closes its streams and node maps first
and supplies a rediscovery callback for procedures that reset the device.
On GigE Vision, save the camera's MAC with `gc_gige_get_mac()` and
rediscover it with `gc_gige_open_by_mac()`. Apply may replace the device
handle after a reset or clear it if rediscovery fails.

To accept signed GUFs, supply a `gc_fwupdate_trust.verify` callback that
validates the detached ASiC-S/CAdES signature and the signer against the
application's trust policy. Set `require_signature` to require a signed
GUF. The sample CLI takes unsigned packages. Package metadata is available
through `gc_fwupdate_info()`. The application can use it when selecting
an upgrade or downgrade. Camera firmware storage and activation are
implemented by device firmware. The GigE integration test models those
operations in memory using editable [camera XML](tests/data/fwupdate-camera.xml)
and [update XML](tests/data/fwupdate-control.xml).

[EMVA FWUpdate 1.0.1](https://www.emva.org/wp-content/uploads/GenICam_FWUpdate_Standard_v1_0_1.pdf)

### USB3 Vision

Build with `-DGC_BUILD_U3V_HOST=ON` for libusb discovery, GenCP register
access, XML retrieval, and single-image capture. On Linux Gadget systems,
`-DGC_BUILD_U3V_CAMERA=ON` adds the FunctionFS camera backend. Both
options default to off. See the [USB3 Vision guide](docs/usb3-vision.md)
for device setup and tested hardware.

### GenTL Producer

Extract `GenTL.h` and pass its containing directory to
`GC_GENTL_INCLUDE_DIR` when configuring the optional Producer.
[EMVA GenTL 1.6 header archive](https://www.emva.org/wp-content/uploads/GenTL_v1_6.zip)

```sh
cmake -S . -B build-gentl -DGC_BUILD_GENTL=ON \
  -DGC_GENTL_INCLUDE_DIR=/path/to/gentl-header
cmake --build build-gentl
ctest --test-dir build-gentl --output-on-failure
```

The Producer builds against the official `GenTL.h`. It provides the
standard function declarations, function pointer types, handles, macros,
and error codes shared by Producers and Consumers. The repository's
[internal.h](src/gentl/internal.h) includes it and declares the
Producer's private state. A C or C++ GenTL Consumer uses the official
header when compiling and loads the Producer's exported functions from
the `.cti` at runtime. EMVA distributes `GenTL.h` separately from this
SDK's installed `include/genicam/` headers.

Load `build-gentl/genicam-gentl.cti` in a GenTL Consumer, or put its
directory in `GENICAM_GENTL64_PATH` for a 64-bit Consumer that uses
automatic discovery. The Producer uses the Host SDK for GigE discovery,
remote XML and port access, and one stream. It delivers images and linear
GenDC containers into contiguous buffers. Consumers can announce composite
buffers for GenDC flows, query segment metadata, and retrieve GVSP Chunk and
Multipart metadata. The Producer exposes stream errors, new-buffer events,
and remote-device events when the camera provides a message channel.
The Producer exports the GenTL 1.6 C ABI. Its System, Interface, Local Device,
and Data Stream ports each publish a [GenTL SFNC 1.2 XML](src/gentl/xml)
with local features. The GigE profile exposes one IPv4 subnet and default
gateway per enumerated interface ID. The node maps configure module events
through `EventSelector` and `EventNotification`. Interface and device loss
events are detected when the corresponding lists are refreshed.

With the camera demo running, the C Consumer demo opens the Producer built
alongside it, reads the remote XML and exposure, and captures one frame. An
optional third argument sets exposure in microseconds.

```sh
./build-gentl/genicam-gentl-control 127.0.0.1 127.0.0.1 2500
```

See the [remaining work](docs/implementation-status.md#remaining-work).

### Transport separation

GenTL enumerates and opens devices through the Host transport registry.
Each backend supplies its discovery, identity, stream metadata, and event
operations. Opened devices and streams use the common Host interfaces for
port access and acquisition. The GigE and USB adapters handle their own
discovery, bootstrap registers, and packet formats.

The registry includes GigE Vision and registers the USB3 Vision adapter
when built with `GC_BUILD_U3V_HOST`. The GenTL module reports the transport
type for each interface and device. See [Host transport interface](src/host/transport.h),
[registry](src/host/transport.c), and
[USB3 Vision setup](docs/usb3-vision.md).

GigE sources are grouped by role. The shared [wire codecs](src/transport/gige/wire),
[Host backend](src/transport/gige/host), and
[Camera backend](src/transport/gige/camera) use `gvcp` for control and events
and `gvsp` for stream packets. A GVCP resend request identifies the packets
that the Camera's GVSP transmitter sends again.

USB3 Vision uses `u3vcp` for GenCP control and `u3vsp` for streaming across
the same role directories. See the [USB3 Vision source layout](docs/usb3-vision.md#source-layout).

## SDK logging

Include `<genicam/log.h>` and register a handler to route SDK diagnostics
to your application's logger. The level starts at `GC_LOG_OFF`. Select
`ERROR`, `WARN`, `INFO`, `DEBUG`, or `TRACE` with `gc_log_set_level()`.
For example, `GC_LOG_WARN` delivers warnings and errors.

```c
#include <genicam/log.h>
#include <stdio.h>

static void sdk_log(void *context, enum gc_log_level level,
		    const char *module, const char *message)
{
	(void)context;
	fprintf(stderr, "[%d] %s %s\n", (int)level, module, message);
}

static void setup_sdk_logging(void)
{
	gc_log_set_handler(sdk_log, NULL);
	gc_log_set_level(GC_LOG_WARN);
}
```

The level can change while the SDK runs. Callbacks run synchronously on
the reporting thread and may run concurrently. The application owns the
handler context and the output destination. Module names identify events
from GigE discovery and control, the camera server, stream summaries,
GenApi XML loading, and firmware updates. The setting is shared by the
components linked into the application. A separately loaded GenTL
Producer has its own library instance.

## Public interfaces

| Header | Purpose |
| --- | --- |
| `host.h`, `gige/host.h` | Device discovery, port access, GenApi, stream receive, and buffer queues |
| `fwupdate.h` | GUF description, device matching, and firmware update execution |
| `camera.h`, `gige/camera.h` | Camera description and register callbacks, GigE device configuration, and frame submission |
| `frame.h`, `status.h` | Shared frame layout and SDK status codes |
| `log.h` | SDK log level and diagnostic callback |
| `sfnc.h` | Names for common standardized features |
| `pfnc.h` | Lookup and row-size calculation for supported pixel formats |
| `gendc.h` | GenDC container views, image containers, and prefetch encoding |
| `gige/chunk.h`, `gige/event.h` | GVSP chunk tags and the GVCP message channel |
| `genicam.h`, `gige.h` | Compatibility includes for existing applications |

The [Host demo](demo/host/control.c) opens a device, loads its node map,
configures the camera, and starts the local stream before executing the
remote acquisition command. Use `gc_stream_receive()` with one buffer,
or use the stream queue to submit and recycle several application buffers.
Queue receive returns a dequeued buffer even when acquisition fails.
Stop the camera and stream, join the host receiver, and close the queue
before closing the stream, node map, and device. Use `gc_device_get_xml()`
to retrieve raw device XML or ZIP bytes and `gc_nodemap_open_xml()` to
parse a local or saved description against the same device port.

The [Camera demo](demo/camera/server.c) opens a camera with its XML,
register callbacks, and optional resend workspace. Those resources live
until close. The GigE backend owns the bootstrap registers and the control
lease. Submit application buffers with `gc_camera_submit_frame()` and
service the camera from one task using `gc_camera_poll()`. A successful
submission borrows the payload until the completion callback. With no
destination, the callback receives `GC_STOPPED`. If a frame was accepted
but remains queued at close, its callback also receives `GC_STOPPED`.
When another task submits a frame, the GigE backend wakes the service task
as soon as the send queue becomes nonempty. Host stream stop also wakes
a blocked receiver, and the heartbeat thread waits until the next
heartbeat or shutdown.

GVSP sockets process up to 16 datagrams at a time. Linux uses
`sendmmsg()` and `recvmmsg()`. Other platforms use the OSAL socket
fallback. The camera sends headers and frame data from separate buffers,
and the Host reuses receive storage sized for the negotiated packet size.

On receive, GVSP clears the portion of the packet bitmap used by the
previous block. GenDC parses the descriptor within received bounds,
checks payload coverage, and zeroes padding gaps in the completed
container. The camera updates the resend cache after handing off the
datagrams.

The GenApi node map builds a name index when it loads the XML. Feature
lookups and node references use this index. In GenTL, buffer handles
have their own index and input and output queues preserve FIFO order.
Event consumers sleep until data, cancellation, or the requested timeout.

## Implementation scope

- GigE Vision 1.2 IPv4/UDP camera profile by default. GVCP implements discovery, register
  and memory I/O, a monitor session, control ownership, and heartbeat. The
  Host also handles bounded pending acknowledgements.
- GVSP supports a single unicast image stream with normal or extended packet
  IDs, all-in image reception, out-of-order data after a leader, duplicate
  detection, and bounded resend requests. The Camera uses classic IDs and
  may keep its last frame in application storage for resend.
- The Host receives standalone Chunk, Extended Chunk images, and GVSP
  Multipart. The Host opens a GVCP message channel for camera events.
  The low-level Camera API can send events and retry unacknowledged messages.
- GenApi 2.1.1 subset, tested with schema 1.1. Supports XML and ZIP descriptions, integer and masked
  registers, float and string registers, byte-array reads and writes, integer and float features, booleans,
  enumerations, commands, access predicates, and a subset of Converter and
  SwissKnife formulas. Formula operators cover arithmetic, bitwise operations,
  shifts, and parentheses. Integer formulas are bounded to the exact integer
  range used by the evaluator. The node map reads current device values on
  demand.
- The PFNC catalog includes the 288 values in the May 2026 EMVA list and
  exposes format lookup and packed, planar, and subsampled image layouts.
- The SFNC 2.8 and GenTL SFNC 1.2 catalogs expose standard names, types,
  access modes, units, and enumeration symbols. The camera XML supplies
  each device's actual features, registers, and availability predicates.
- GenDC 1.2 for final linear containers in memory and over GVSP/UDP,
  using GigE Vision 3.0.00 sections 25.4 and 36.62–36.70 as reference.
  The opt-in camera profile advertises version 2.2 and transmits a
  single flow with a final descriptor and optional retransmissions. Its demo
  exposes the GenDC features from SFNC 2.8 section 27.2.
  The host assembles data by absolute offset, handles mixed packets, and
  uses the final descriptor even if a preliminary one was transmitted.
  The SDK limits UDP GenDC containers to 64 MiB.

The sources identify their protocol and version. Refer to the
[EMVA GenICam documents](https://www.emva.org/standards-technology/genicam/genicam-downloads/)
and the [A3 GigE Vision specifications](https://www.automate.org/vision/vision-standards/download-the-gige-vision-standard).
The A3 full specifications require a download request. Current results describe
the implemented profile and interoperability exercised by the tests.

## OSAL and tests

`src/osal/osal.c` is the Linux and Windows platform implementation. It adapts
threading and clock primitives from the supplied IPC OSAL and adds IPv4
networking. For an RTOS port, implement the same internal `src/osal/osal.h`
interface in `osal.c`, or select a separate file with `GC_OSAL_SOURCE`. Use
`GC_OSAL_LIBRARIES` for the RTOS networking, threading, or C math libraries
required by the port. The port needs a TCP/IP stack that exposes UDP,
a monotonic clock, and the specified synchronization primitives.
The Host build also requires Expat and zlib.

Tests cover local camera and host integration, compressed XML and feature
access, control contention, pending acknowledgements, frame assembly and
resend, buffer ownership and shutdown, and GenDC encoding, parsing,
capability negotiation, out-of-order packets, and extended-ID resend.
With the optional Producer enabled, Linux tests also cover CTI discovery,
exclusive control, XML retrieval, Chunk and Multipart buffers, and
acquisition and remote-device events. A memory transport exercises
GenTL discovery, virtual segments, and delivery into a two-flow
composite buffer without using GigE.
