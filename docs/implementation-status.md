# Implementation status

The GenDC transport is in commit `264b90e`. Commit `ae7f787` adds the
initial GenTL Producer and the standard GenDC features in the camera demo.

## Completed

| Area | Implemented scope |
| --- | --- |
| SDK | Separate C11 Host, Camera, and Common libraries with a shared OSAL. The Camera and Host demos use synthetic images and editable camera XML. |
| GigE Vision control | IPv4/UDP GVCP discovery, bootstrap register and memory access, XML retrieval, monitor and control sessions, exclusive access, and heartbeat. The Host also handles pending acknowledgements. |
| GigE Vision images | One unicast GVSP stream. The Camera transmits classic image packets. The Host receives classic and extended IDs and all-in images. The stream handles duplicate and out-of-order packets after a leader and supports bounded resend requests. |
| GenApi 2.1.1 | XML and ZIP descriptions, nested groups, aliased values, indexed registers, indexed integer and float values, StructReg fields, access predicates, commands, and selected formulas. A device can publish its register port under a custom name. |
| PFNC 2.5 | The May 2026 value list supplies 288 IDs, including 12 legacy GVSP IDs. The SDK exposes lookup, plane sizes and offsets, and image and line boundary modes for packed, grouped, planar and subsampled data. |
| SFNC 2.8 | The Device reference catalog covers 811 nodes, including categories and the port, and their enumeration symbols. The device XML determines available features and their bindings. |
| USB3 Vision | Optional libusb Host and Linux FunctionFS Camera backends. The baseline profile includes USB interface discovery, GenCP ReadMem and WriteMem, device XML, one image stream, and the GenTL transport registry. |
| FWUpdate 1.0.1 | Optional Host library and GigE Vision CLI. Reads GUFs, evaluates PCRE2 conditions, and executes all five procedure steps. Uploads over SFNC File Access Control and rediscovery uses transport identity. Signed packages use an application-provided CAdES verifier. |
| GenDC 1.2 | Parse final linear containers and their components and parts. Encode single-image containers and prefetch descriptors. The Camera and Host negotiate GenDC over GVSP/UDP, with extended IDs, offset-based assembly, and resend. The Camera transmits one flow. The UDP container limit is 64 MiB. |
| GenDC device features | The camera demo publishes streaming mode and status, a prefetch descriptor, and a flow mapping table through its editable XML. The Host can read byte-array nodes through `gc_feature_get_register()`. |
| GenTL 1.6 Producer | Optional `genicam-gentl.cti` using the Host transport registry and common device and stream operations. Supports interface and device enumeration, remote port and XML access, buffer lifecycle, Chunk and Multipart queries, GenDC composite buffers and segment queries, and new-buffer, stream-error and remote-device events. |
| GenTL SFNC 1.2 | The reference catalog covers all 185 nodes across System, Interface, Device, Data Stream and Buffer. Four local module node maps supply identity, enumeration, GigE network metadata, stream counters, and event control. The Producer supports local events, feature invalidation and one-shot notification changes. |
| GenTL Consumer demo | The C demo uses the Producer's standard API to discover a camera, load its XML, read or set exposure, and capture a frame. |
| Shared GenDC codecs | Camera and Host link the same container and Flow Mapping Table codecs in `genicam::common`. |
| GVSP Chunk and Multipart | Host receives standalone Chunk, legacy and current Extended Chunk images, and Multipart. It validates bounds and packet coverage and exposes frame and part metadata to GenTL. |
| GigE Vision device events | Host receives and acknowledges GVCP events and suppresses duplicates. The low-level Camera API sends events and retries delivery. |

The Camera advertises GigE Vision 1.2 by default and 2.2 with GenDC enabled.
The GenDC GVSP implementation references GigE Vision 3.0.00 sections 25.4
and 36.62–36.70.
[A3 GigE Vision specifications](https://www.automate.org/vision/vision-standards/download-the-gige-vision-standard) ·
[EMVA GenICam specifications](https://www.emva.org/standards-technology/genicam/genicam-downloads/)

## Standards coverage audit

- The PFNC compatibility header and SDK catalog match all 288 IDs in the
  current EMVA value list. The layout API reports storage sizes and strides
  for raw pixels. It also distinguishes the legacy GigE encoding namespace.
  Color conversion, demosaicing, and compressed-payload decoding are
  outside the image layout API. [EMVA PFNC 2.5](https://www.emva.org/wp-content/uploads/GenICam_PFNC_2_5.pdf) ·
  [Pixel format value list](https://www.emva.org/wp-content/uploads/GenICamPixelFormatValues.pdf)
- `gc_sfnc_find()` reports the standard's node type, unit, access and
  enumeration symbols. `gc_feature_*` works on the live camera's node map.
  A Camera application supplies the sensor operations for features such as
  exposure, triggering and lens control through its XML and register callbacks.
  [EMVA SFNC 2.8 and GenTL SFNC 1.2 reference XML](https://www.emva.org/standards-technology/genicam/genicam-downloads-archive/)
- All 64 GenTL 1.6 entry points from `GenTL.h` are exported. Individual
  commands and payload features depend on the selected backend. System,
  Interface, Device and Data Stream publish local XML. A Buffer local XML
  port is pending. Device identity and the Buffers Discarded event now have
  their standard local features.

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
- The GenApi loader opened the device SFNC 2.8 reference and all five
  GenTL SFNC 1.2 references. The device reference yielded 3,220 nodes
  including enumeration entries. Regression tests exercise mutable
  selectors, indexed values, register fields, and GVSP packing across lines.
- Windows x64 cross-compilation with MinGW produced the SDK, GigE Vision
  demos, the USB3 Vision Host demo, and a `.cti` DLL with libusb.
  Runtime testing used Linux.

## Remaining work

CLProtocol 1.2 is deferred.

| Item | Completion criteria |
| --- | --- |
| GenApi 2.1.1 | Implement multi-port routing, chunk and event port binding, `pValueCopy`, inline register formulas, and caching and invalidation. Verify formula and access behavior against the reference implementation. |
| SFNC 2.8 | Verify each Camera profile against its actual sensor features and transport capabilities. |
| GenTL SFNC 1.2 | Add Buffer XML and local transport controls such as action commands, Force IP, per-link command settings, packet negotiation and chunk limits. Wire features to real backend capabilities. |
| GenDC 1.2 | Add a general writer for multiple components, parts and flows. Cover more part metadata and verify external producers and consumers. |
| GenCP 1.3.1 | Extend the USB control subset with other supported commands and capabilities, and bind the event interface when the target hardware supports it. |
| FWUpdate interoperability | Exercise vendor GUFs and production CAdES trust integration with physical devices. Add GUID-based rediscovery for USB3 Vision firmware updates. |
| USB3 Vision 1.2 | Verify the baseline against A3 specifications and production cameras. Add Device Info and GUID support on the Camera gadget, verify SuperSpeed, and cover event and GenDC streams. [A3 USB3 Vision specification request](https://www.automate.org/vision/vision-standards/usb3-vision-standard-download-standard-specification) |
| GigE Vision 3.0 GVRSP over RDMA | Implement the RDMA stream path, including configuration, buffer registration, credits, and stream teardown. Verify GenDC transfer and recovery with a supported RDMA environment. |
| GVSP Chunk and Multipart transmitters | Add these payload encoders to the Camera SDK. Verify metadata, part boundaries, and delivery with a third-party Host. |
| Windows x64 runtime | Run GigE Vision and USB3 Vision discovery, parameter access, image capture and `.cti` loading with a native Windows Consumer. Verify GenDC capture over GigE Vision. |
| RTOS OSAL port | Implement and test the OSAL on the selected RTOS once the target platform is chosen. |
