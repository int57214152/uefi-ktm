# KTM experimental USB snapshot exporter

Host-built candidate; physical enumeration and transfer remain unverified.
This tool starts only when selected in Tools. It captures formatted Advanced
Logger lines before starting USB, up to 256 KiB. It does not collect subsequent
USB diagnostic lines, SEC framebuffer-only output, or post-ExitBootServices XNU
output. Advanced Logger and QR export remain available.

It uses the standard UsbfnIo GUID/ABI in MdePkg, restricted to the observed
revision 0x10003. An earlier probe found one interface with only BY_HANDLE_PROTOCOL
readers. This driver checks current users again, refuses driver/child/exclusive claims, then opens
BY_DRIVER. It does not disconnect another driver or use UsbDevice/FFU/mass
storage. No physical storage or write commands are exposed.

USB 2 full/high speed only; use a USB 2 data cable for the initial test.
There is one vendor interface and an unused bulk IN endpoint. The actual
snapshot is read through EP0 vendor control IN requests:

| Request | Parameters | Returned data |
| --- | --- | --- |
| C0/50 | value=index=0 | 32-byte UXLG0001 header |
| C0/51 | offset=value+(index<<16), length<=4096 | bounded snapshot slice |
| C0/53 | CRC=value+(index<<16), length=8 | DONE + little-endian CRC |

Header layout is `<8sQIIQ`: magic, per-run counter session, length, CRC32,
reserved zero. The PC checks the complete length and CRC before requesting
53. Its acknowledgement allows the device tool to exit after the USB status
stage completes. This is integrity checking, not authentication. Cancellation
or timeout without acknowledgement is reported as aborted/timeout, not success.

The event pump is limited to 120 seconds. Enter/Escape cancels. Ambiguous EP0
preemption, reset during transfer, unexpected completion, or unsupported speed
ends the session. It aborts EP0, stops the controller, then frees DMA memory and
closes the protocol claim. If StopController fails, it retains the buffers and
claim and refuses another run until reboot, avoiding reuse of unproven DMA.
The complete descriptor pointer graph has static lifetime for that failure path.

Microsoft OS 1.0 descriptors request automatic WinUSB binding and publish the
private interface GUID used by `scripts/receive_usb_log.py`. Windows receiver
uses SetupAPI and WinUSB through ctypes, with no external Python packages.
It verifies VID/PID/bcdDevice and accepts only read control requests.

VID/PID **1209:0001 is for private testing only**. It is not an allocated UniXNU
production identity and must not be used to redistribute firmware. An assigned
identity and compatibility testing are required before distribution.

Primary references:
- https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/automatic-installation-of-winusb
- https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-functions-for-pipe-policy-modification
- https://pid.codes/1209/0001/

Generated descriptor bytes: `scripts/usb_log_descriptors.py`.
Host checks: `scripts/test_usb_log_receiver.py`, `scripts/test_usb_log_format.py`.
Passing those checks does not establish a working device USB implementation.
