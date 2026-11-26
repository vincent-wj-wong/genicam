# Implementation status

The GenDC transport is in commit `264b90e`. Commit `ae7f787` adds the
GenTL Producer and the standard GenDC features in the camera demo.

## Completed

| Area | Implemented scope |
| --- | --- |
| SDK | Separate C11 Host, Camera, and Common libraries with a shared OSAL. The Camera and Host demos use synthetic images and editable camera XML. |
| GigE Vision control | IPv4/UDP GVCP discovery, bootstrap register and memory access, XML retrieval, monitor and control sessions, exclusive access, and heartbeat. The Host also handles pending acknowledgements. |
| GigE Vision images | One unicast GVSP stream. The Camera transmits classic image packets. The Host receives classic and extended IDs and all-in images. The stream handles duplicate and out-of-order packets after a leader and supports bounded resend requests. |
| GenApi, SFNC, and PFNC | GenApi 2.1.1 subset with schema 1.1 XML or ZIP, register access, feature reads and writes, commands, and selected formulas. The SDK uses SFNC 2.8 feature names and supports a PFNC 2.5 subset for Mono, Bayer, RGB, and BGR. |
| GenDC 1.2 | Parse final linear containers and their components and parts. Encode single-image containers and prefetch descriptors. The Camera and Host negotiate GenDC over GVSP/UDP, with extended IDs, offset-based assembly, and resend. The Camera transmits one flow. The UDP container limit is 64 MiB. |
| GenDC device features | The camera demo publishes streaming mode and status, a prefetch descriptor, and a flow mapping table through its editable XML. The Host can read byte-array nodes through `gc_feature_get_register()`. |
| GenTL 1.6 Producer | Optional `genicam-gentl.cti` using the Host SDK. Supports interface and device enumeration, remote port and XML access, one stream, buffer lifecycle, metadata, and new-buffer events. Delivers image frames and linear GenDC containers in contiguous buffers. |

The Camera advertises GigE Vision 1.2 by default and 2.2 with GenDC enabled.
The GenDC GVSP implementation references GigE Vision 3.0.00 sections 25.4
and 36.62–36.70.
[A3 GigE Vision specifications](https://www.automate.org/vision/vision-standards/download-the-gige-vision-standard) ·
[EMVA GenICam specifications](https://www.emva.org/standards-technology/genicam/genicam-downloads/)

## Verification completed

- The default Linux build passed three CTest suites. The Producer build passed
  four suites, including a C Consumer test for the `.cti`. The four suites
  also passed under AddressSanitizer and UndefinedBehaviorSanitizer.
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
| GVSP Chunk and Multipart | Add sender and receiver paths for both payload types. Verify metadata, part boundaries, bounds checks, and handling of missing packets with fixtures. |
| GigE Vision device events | Send and receive device events, expose them through the SDK, and verify acknowledgements and timeout behavior. |
| GenTL SFNC 1.2 local features | Complete the required local module XML and the underlying port registers for the supported GigE profile. Verify access to those features with a GenTL Consumer. |
| GenTL composite buffers and per-flow segments | Support multi-segment buffer announcement and revocation, map GenDC flows to segments, and report segment metadata. Verify delivery across multiple segments and handling of undersized segments. |
| Windows x64 runtime | Run discovery, parameter access, image and GenDC capture, and `.cti` loading with a native Windows Consumer. |
| RTOS OSAL port | Implement and test the OSAL on the selected RTOS once the target platform is chosen. |
