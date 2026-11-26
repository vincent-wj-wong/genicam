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
| GenDC 1.2 | Parse final linear containers and their components and parts. Encode single-image containers and prefetch descriptors. The Camera and Host negotiate GenDC over GVSP/UDP, with extended IDs, offset-based assembly, and resend. The Camera transmits one flow. The UDP container limit is 64 MiB. |
| GenDC device features | The camera demo publishes streaming mode and status, a prefetch descriptor, and a flow mapping table through its editable XML. The Host can read byte-array nodes through `gc_feature_get_register()`. |
| GenTL 1.6 Producer | Optional `genicam-gentl.cti` using the Host transport registry and common device and stream operations. Supports interface and device enumeration, remote port and XML access, buffer lifecycle, Chunk and Multipart queries, GenDC composite buffers and segment queries, and new-buffer, stream-error and remote-device events. |
| GVSP Chunk and Multipart | Host receives standalone Chunk, legacy and current Extended Chunk images, and Multipart. It validates bounds and packet coverage and exposes frame and part metadata to GenTL. |
| GigE Vision device events | Host receives and acknowledges GVCP events and suppresses duplicates. The low-level Camera API sends events and retries delivery. |

The Camera advertises GigE Vision 1.2 by default and 2.2 with GenDC enabled.
The GenDC GVSP implementation references GigE Vision 3.0.00 sections 25.4
and 36.62–36.70.
[A3 GigE Vision specifications](https://www.automate.org/vision/vision-standards/download-the-gige-vision-standard) ·
[EMVA GenICam specifications](https://www.emva.org/standards-technology/genicam/genicam-downloads/)

## Verification completed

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
- Windows x64 cross-compilation with MinGW produced the SDK, demos, and a
  `.cti` DLL. These runtime results were obtained on Linux.

## Remaining work

| Item | Completion criteria |
| --- | --- |
| USB3 Vision 1.2 | Obtain the formal A3 specification. Add Host and Camera transport backends for discovery, control and XML access, and acquisition. Exercise transfers and recovery with simulated USB traffic, then check interoperability when a USB3 Vision device and a suitable device-side USB platform are available. [A3 USB3 Vision specification request](https://www.automate.org/vision/vision-standards/usb3-vision-standard-download-standard-specification) |
| GigE Vision 3.0 GVRSP over RDMA | Implement the RDMA stream path, including configuration, buffer registration, credits, and stream teardown. Verify GenDC transfer and recovery with a supported RDMA environment. |
| GVSP Chunk and Multipart transmitters | Add these payload encoders to the Camera SDK. Verify metadata, part boundaries, and delivery with a third-party Host. |
| GenTL SFNC 1.2 local features | Complete the required local module XML and the underlying port registers for the supported GigE profile. Verify access to those features with a GenTL Consumer. |
| Additional GenTL module events | Define module and feature event sources when the corresponding local features originate notifications. |
| Windows x64 runtime | Run discovery, parameter access, image and GenDC capture, and `.cti` loading with a native Windows Consumer. |
| RTOS OSAL port | Implement and test the OSAL on the selected RTOS once the target platform is chosen. |
