# Implementation status

The GenDC transport is in commit `264b90e`. Commit `ae7f787` adds the
initial GenTL Producer and the standard GenDC features in the camera demo.

## Completed

| Area | Implemented scope |
| --- | --- |
| SDK | Separate C11 Host, Camera, and Common libraries with a shared OSAL. The Camera and Host demos use synthetic images and editable camera XML. |
| GigE Vision control | IPv4/UDP GVCP discovery, bootstrap register and memory access, XML retrieval, monitor and control sessions, exclusive access, and heartbeat. The Host also handles pending acknowledgements. |
| GigE Vision images | One unicast GVSP stream. The Camera transmits classic image packets. The Host receives classic and extended IDs and all-in images. The stream handles duplicate and out-of-order packets after a leader and supports bounded resend requests. |
| GenApi, SFNC, and PFNC | GenApi 2.1.1 subset with schema 1.1 XML or ZIP, register access, feature reads and writes, commands, and selected formulas. The SDK uses SFNC 2.8 feature names and supports a PFNC 2.5 subset for Mono, Bayer, RGB, and BGR. |
| USB3 Vision | Optional libusb Host and Linux FunctionFS Camera backends. The baseline profile includes USB interface discovery, GenCP ReadMem and WriteMem, device XML, one image stream, and the GenTL transport registry. |
| FWUpdate 1.0.1 | Optional Host library and GigE Vision CLI. Reads GUFs, evaluates PCRE2 conditions, and executes all five procedure steps. Uploads over SFNC File Access Control and rediscovery uses transport identity. Signed packages use an application-provided CAdES verifier. |
| GenDC 1.2 | Parse final linear containers and their components and parts. Encode single-image containers and prefetch descriptors. The Camera and Host negotiate GenDC over GVSP/UDP, with extended IDs, offset-based assembly, and resend. The Camera transmits one flow. The UDP container limit is 64 MiB. |
| GenDC device features | The camera demo publishes streaming mode and status, a prefetch descriptor, and a flow mapping table through its editable XML. The Host can read byte-array nodes through `gc_feature_get_register()`. |
| GenTL 1.6 Producer | Optional `genicam-gentl.cti` using the Host transport registry and common device and stream operations. Supports interface and device enumeration, remote port and XML access, buffer lifecycle, Chunk and Multipart queries, GenDC composite buffers and segment queries, and new-buffer, stream-error and remote-device events. |
| GenTL SFNC 1.2 | Four local module node maps cover identity, enumeration, GigE network metadata, stream counters, and event control. The Producer emits local module events for list changes, detected loss, and stream activity. It also supports feature invalidation and one-shot notification changes. |
| GenTL Consumer demo | The C demo uses the Producer's standard API to discover a camera, load its XML, read or set exposure, and capture a frame. |
| Shared GenDC codecs | Camera and Host link the same container and Flow Mapping Table codecs in `genicam::common`. |
| GVSP Chunk and Multipart | Host receives standalone Chunk, legacy and current Extended Chunk images, and Multipart. It validates bounds and packet coverage and exposes frame and part metadata to GenTL. |
| GigE Vision device events | Host receives and acknowledges GVCP events and suppresses duplicates. The low-level Camera API sends events and retries delivery. |

The Camera advertises GigE Vision 1.2 by default and 2.2 with GenDC enabled.
The GenDC GVSP implementation references GigE Vision 3.0.00 sections 25.4
and 36.62–36.70.
[A3 GigE Vision specifications](https://www.automate.org/vision/vision-standards/download-the-gige-vision-standard) ·
[EMVA GenICam specifications](https://www.emva.org/standards-technology/genicam/genicam-downloads/)

## Verification completed

- A UNI-T UTI591A RV1126B-P AMP board at 480 Mbit/s served editable GenApi
  XML and 320 × 240 Mono8 frames to the Linux USB Host. The GenTL C demo
  wrote exposure and received a frame through the same USB cable. Aravis
  discovered the gadget and read and wrote GenApi features. The automated
  USB Host test exercises pending acknowledgements, a small destination
  buffer, an invalid trailer, and stream restart.

- FWUpdate ran all five steps against a simulated GigE Vision camera.
  The test covers signed-package callback dispatch, condition matching,
  damaged payloads before device writes, a command timeout, partial file
  writes, assertion failures, and MAC-based rediscovery after reset.
- The default Linux build passed three CTest suites. The Producer build
  passed five, including the same GenTL code using a memory backend that
  delivers two GenDC flows. All five suites passed with AddressSanitizer
  and UndefinedBehaviorSanitizer.
- The C Consumer tests exercise composite and virtual segments, legacy and
  current Chunk data, reordered Multipart packets, stream-error events,
  and acknowledged remote-device events.
- The GenDC UDP tests covered capability negotiation, reordered packets,
  duplicates, an extended-ID resend, and rejection of overlapping packet data.
  The demos captured five synthetic 640 × 480 Mono8 frames and saved a PGM.
- Aravis Viewer discovered the camera after a refresh. A separate Aravis
  test received ordinary image frames from the GenDC-capable camera demo.
- Harvesters 1.4.3 loaded the `.cti`, read and wrote exposure, and checked ten
  image frames across two acquisition sessions. The C Consumer test also
  read GenDC metadata and decoded a GenDC container delivered by the `.cti`.
- The four local module XML files passed GenApi 1.1 schema validation. The
  GenApi Consumer read features from each local module and used the generic
  event adapter to consume a System event. The C Consumer demo wrote
  exposure and captured one 640 × 480 frame from the simulated camera.
- Windows x64 cross-compilation with MinGW produced the SDK, GigE Vision
  demos, the USB3 Vision Host demo, and a `.cti` DLL with libusb.
  Runtime testing used Linux.

## Remaining work

CLProtocol 1.2 is deferred.

| Item | Completion criteria |
| --- | --- |
| GenApi 2.1.1 | Extend the C engine with schema 1.1 node types and properties beyond the current feature subset. Verify indexed and multi-port registers, caching and invalidation, and formula behavior against the reference implementation. |
| SFNC 2.8 | Document feature coverage by camera profile. Validate standard names, types, units, and access modes when the camera advertises each capability. |
| PFNC 2.5 | Cover the published pixel format identifiers and verify data layout handling by format family, including packed, planar, and subsampled formats. |
| GenTL SFNC 1.2 | Check all mandatory and conditional local module features against supported transport capabilities. Exercise optional feature groups such as persistent IP and network configuration when the transport supports them. |
| FWUpdate interoperability | Exercise vendor GUFs and production CAdES trust integration with physical devices. Add GUID-based rediscovery for USB3 Vision firmware updates. |
| USB3 Vision 1.2 | Verify the baseline against A3 specifications and production cameras. Add Device Info and GUID support on the Camera gadget, verify SuperSpeed, and cover event and GenDC streams. [A3 USB3 Vision specification request](https://www.automate.org/vision/vision-standards/usb3-vision-standard-download-standard-specification) |
| GigE Vision 3.0 GVRSP over RDMA | Implement the RDMA stream path, including configuration, buffer registration, credits, and stream teardown. Verify GenDC transfer and recovery with a supported RDMA environment. |
| GVSP Chunk and Multipart transmitters | Add these payload encoders to the Camera SDK. Verify metadata, part boundaries, and delivery with a third-party Host. |
| Windows x64 runtime | Run GigE Vision and USB3 Vision discovery, parameter access, image capture and `.cti` loading with a native Windows Consumer. Verify GenDC capture over GigE Vision. |
| RTOS OSAL port | Implement and test the OSAL on the selected RTOS once the target platform is chosen. |
