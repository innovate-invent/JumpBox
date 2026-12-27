#!/usr/bin/env python3
"""Play a USB device with a bulk endpoint each way, for a QEMU machine.

Usage: usb-device.py [--hid [--drop N]] [--composite] [--id VID:PID]
           QEMU LINK

QEMU is the address of QEMU's usb-redir character device, a Unix socket's
path or HOST:PORT, for QEMU options such as
    -chardev socket,id=usb,path=QEMU,server=on,wait=off
    -device usb-redir,chardev=usb
Connecting plugs the device in and ending this script unplugs it. What the
machine writes to the device comes out of a pseudo-terminal linked as LINK,
and what is written there is what the machine reads, so
`jumpbox.com relay -t LINK` is the device's side of a session.

The interface is vendor-specific, and Microsoft OS 2.0 descriptors make Windows
give it its WinUSB driver. With --composite it is the second of two, after one
that has no endpoints.

With --hid the interface is a HID one with a vendor-defined usage page and
reports of 64 bytes each way, one at most each ms from the device, and the
other interface that --composite adds is a keyboard. --drop loses every Nth
report in each direction.

The protocol is described at
https://gitlab.freedesktop.org/spice/usbredir/-/blob/main/docs/usb-redirection-protocol.md
"""
import argparse
import errno
import os
import select
import socket
import struct
import time
import tty

PACKET = 512  # bytes, the bulk packet size at high speed
EP_IN, EP_OUT = 0x81, 0x01
EP_KEYS = 0x82  # the keyboard's endpoint
REPORT = 64  # bytes in a HID report
REPORT_INTERVAL = 0.001  # s between HID reports from the device
HID_INTERVAL = 4  # bInterval at high speed: 2^(4-1) microframes, 1 ms
VENDOR_CODE = 0x20  # the control request that Windows fetches its descriptors with
INTERFACE_GUID = "{9d5c2f0e-6a43-4b1c-8f27-51f0a3f6b7c4}"  # made up for this script
WINDOWS_8_1 = 0x06030000  # the first version with Microsoft OS 2.0 descriptors

# usb-redir packet types, capabilities, statuses and values.
HELLO, CONNECT, RESET, INTERFACE_INFO, EP_INFO = 0, 1, 3, 4, 5
SET_CONFIGURATION, GET_CONFIGURATION, CONFIGURATION_STATUS = 6, 7, 8
SET_ALT, GET_ALT, ALT_STATUS = 9, 10, 11
START_INTERRUPT, STOP_INTERRUPT, INTERRUPT_STATUS = 15, 16, 17
CANCEL, CONTROL, BULK, INTERRUPT = 21, 100, 101, 103
CAP_DEVICE_VERSION, CAP_PACKET_SIZE, CAP_64BIT_IDS, CAP_32BIT_BULK = 1, 4, 5, 6
CAPABILITIES = sum(1 << c for c in (CAP_DEVICE_VERSION, CAP_PACKET_SIZE,
                                    CAP_64BIT_IDS, CAP_32BIT_BULK))
SUCCESS, CANCELLED, STALL = 0, 1, 4
SPEED_HIGH = 2
TYPE_CONTROL, TYPE_BULK, TYPE_INTERRUPT, TYPE_INVALID = 0, 2, 3, 255
BULK_HEADER = "<BBHIH"
CONTROL_HEADER = "<BBBBHHH"
INTERRUPT_HEADER = "<BBH"

# HID report descriptors: a vendor's page with a report each way, and a boot
# keyboard's keys (HID specification 1.11, appendix B.1, without its lights).
VENDOR_REPORTS = bytes.fromhex(
    "0600ff 0901 a101 1500 26ff00 7508" f"95{REPORT:02x} 0901 8102 0902 9102 c0")
KEYBOARD_REPORTS = bytes.fromhex(
    "0501 0906 a101 0507 19e0 29e7 1500 2501 7501 9508 8102"
    "9501 7508 8101 9506 7508 1500 2565 0507 1900 2965 8100 c0")


def utf16(text):
    return text.encode("utf-16-le")


class Descriptors:
    def __init__(self, vendor, product, composite):
        self.bulk_interface = 1 if composite else 0
        interfaces = self.bulk_interface + 1
        self.device = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0210, 0, 0, 0, 64,
                                  vendor, product, 0x0100, 1, 2, 3, 1)
        body = b""
        if composite:
            body += struct.pack("<9B", 9, 4, 0, 0, 0, 0xff, 0, 0, 0)
        body += struct.pack("<9B", 9, 4, self.bulk_interface, 0, 2, 0xff, 0, 0, 0)
        for endpoint in EP_IN, EP_OUT:
            body += struct.pack("<BBBBHB", 7, 5, endpoint, TYPE_BULK, PACKET, 0)
        self.config = struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), interfaces,
                                  1, 0, 0x80, 50) + body
        self.strings = [None, "JumpBox", "Test bulk device", "0001"]
        self.windows = self.windows_set(composite)
        platform = bytes.fromhex("df60ddd88945c74c9cd2659d9e648a9f")
        capability = struct.pack("<BBBB16sIHBB", 28, 16, 5, 0, platform,
                                 WINDOWS_8_1, len(self.windows), VENDOR_CODE, 0)
        self.bos = struct.pack("<BBHB", 5, 15, 5 + len(capability), 1) + capability

    def windows_set(self, composite):
        """The Microsoft OS 2.0 descriptor set, asking for WinUSB."""
        name = utf16("DeviceInterfaceGUIDs\0")
        guids = utf16(INTERFACE_GUID + "\0\0")
        body = struct.pack("<HH8s8s", 20, 3, b"WINUSB", b"")
        body += struct.pack("<HHHH", 10 + len(name) + len(guids), 4, 7, len(name))
        body += name + struct.pack("<H", len(guids)) + guids
        if composite:
            body = struct.pack("<HHBBH", 8, 2, self.bulk_interface, 0,
                               8 + len(body)) + body
            body = struct.pack("<HHBBH", 8, 1, 0, 0, 8 + len(body)) + body
        return struct.pack("<HHIH", 10, 0, WINDOWS_8_1, 10 + len(body)) + body

    def get(self, request_type, request, value, index):
        """The reply to a control request that reads, or None to refuse it."""
        kind, number = value >> 8, value & 0xff
        if (request_type, request, index) == (0xc0, VENDOR_CODE, 7):
            return self.windows
        if (request_type, request) == (0x80, 0):  # GET_STATUS
            return b"\0\0"
        if (request_type, request) != (0x80, 6):  # GET_DESCRIPTOR
            return None
        if kind == 3 and number == 0:
            return struct.pack("<BBH", 4, 3, 0x0409)
        if kind == 3 and number < len(self.strings):
            text = utf16(self.strings[number])
            return struct.pack("<BB", 2 + len(text), 3) + text
        return {1: self.device, 2: self.config, 15: self.bos}.get(kind)


class HidDescriptors(Descriptors):
    """The same device with HID interfaces, which Windows knows by itself."""

    def __init__(self, vendor, product, composite):
        super().__init__(vendor, product, composite)
        self.reports = [KEYBOARD_REPORTS] if composite else []
        body = self.interface(0, 1, 1, [(EP_KEYS, 8)]) if composite else b""
        self.reports.append(VENDOR_REPORTS)
        body += self.interface(self.bulk_interface, 0, 0, [(EP_IN, REPORT), (EP_OUT, REPORT)])
        self.config = struct.pack("<BBHBBBBB", 9, 2, 9 + len(body),
                                  self.bulk_interface + 1, 1, 0, 0x80, 50) + body
        self.device = self.device[:2] + struct.pack("<H", 0x0200) + self.device[4:]
        self.strings[2] = "Test HID device"

    def interface(self, number, subclass, protocol, endpoints):
        body = struct.pack("<9B", 9, 4, number, 0, len(endpoints), 3, subclass, protocol, 0)
        body += struct.pack("<BBHBBBH", 9, 0x21, 0x0111, 0, 1, 0x22, len(self.reports[number]))
        for endpoint, size in endpoints:
            body += struct.pack("<BBBBHB", 7, 5, endpoint, TYPE_INTERRUPT, size, HID_INTERVAL)
        return body

    def get(self, request_type, request, value, index):
        if (request_type, request, value >> 8) == (0x81, 6, 0x22):
            return self.reports[index] if index < len(self.reports) else None
        if value >> 8 == 15 or request == VENDOR_CODE:
            return None
        return super().get(request_type, request, value, index)


class Device:
    interface_class = b"\xff"

    def __init__(self, sock, terminal, descriptors, vendor, product):
        self.sock, self.terminal, self.descriptors = sock, terminal, descriptors
        self.buffer = b""
        self.long_ids = False  # until QEMU has said it takes them
        self.reads = []  # (id, stream, length) of transfers waiting for data
        self.writes = []  # [id, stream, length, data left for the terminal]
        self.send(HELLO, 0, struct.pack("<64sI", b"jumpbox test device", CAPABILITIES))
        self.receive_hello()
        self.describe(vendor, product)

    def send(self, kind, ident, body):
        form = "<IIQ" if self.long_ids else "<III"
        self.sock.sendall(struct.pack(form, kind, len(body), ident) + body)

    def packet(self):
        """Take one whole packet from the buffer, or None."""
        size = 16 if self.long_ids else 12
        if len(self.buffer) < size:
            return None
        kind, length, ident = struct.unpack_from(
            "<IIQ" if self.long_ids else "<III", self.buffer)
        if len(self.buffer) < size + length:
            return None
        body = self.buffer[size:size + length]
        self.buffer = self.buffer[size + length:]
        return kind, ident, body

    def receive(self):
        data = self.sock.recv(65536)
        if not data:
            raise SystemExit("QEMU closed the connection")
        self.buffer += data

    def receive_hello(self):
        while not (packet := self.packet()):
            self.receive()
        assert packet[0] == HELLO, packet
        capabilities, = struct.unpack_from("<I", packet[2], 64)
        assert capabilities & CAPABILITIES == CAPABILITIES, hex(capabilities)
        self.long_ids = True

    def endpoints(self):
        """The endpoints beside the control ones: (address, type, size, interface)."""
        number = self.descriptors.bulk_interface
        return [(EP_OUT, TYPE_BULK, PACKET, number), (EP_IN, TYPE_BULK, PACKET, number)]

    def describe(self, vendor, product):
        interfaces = self.descriptors.bulk_interface + 1
        pad = bytes(32)
        self.send(INTERFACE_INFO, 0, struct.pack("<I32s32s32s32s", interfaces,
                  bytes(range(interfaces)), self.interface_class * interfaces, pad, pad))
        kinds, owners, sizes = [TYPE_INVALID] * 32, [0] * 32, [0] * 32
        intervals = [0] * 32
        for endpoint, kind, size, owner in ((0x00, TYPE_CONTROL, 64, 0),
                (0x80, TYPE_CONTROL, 64, 0), *self.endpoints()):
            i = (endpoint & 15) + (16 if endpoint & 0x80 else 0)
            kinds[i], sizes[i], owners[i] = kind, size, owner
            if kind == TYPE_INTERRUPT:
                intervals[i] = HID_INTERVAL
        self.send(EP_INFO, 0, bytes(kinds) + bytes(intervals) + bytes(owners)
                  + struct.pack("<32H", *sizes))
        self.send(CONNECT, 0, struct.pack("<BBBBHHH", SPEED_HIGH, 0, 0, 0,
                                          vendor, product, 0x0100))

    def reply_bulk(self, endpoint, ident, stream, status, length, data=b""):
        self.send(BULK, ident, struct.pack(BULK_HEADER, endpoint, status,
                  length & 0xffff, stream, length >> 16) + data)

    def control(self, ident, body):
        head = struct.calcsize(CONTROL_HEADER)
        endpoint, request, request_type, _, value, index, length = struct.unpack(
            CONTROL_HEADER, body[:head])
        data, status = b"", SUCCESS
        if request_type & 0x80:
            data = self.descriptors.get(request_type, request, value, index)
            if data is None:
                data, status = b"", STALL
            data = data[:length]
            length = len(data)
        self.send(CONTROL, ident, struct.pack(CONTROL_HEADER, endpoint, request,
                  request_type, status, value, index, length) + data)

    def cancel(self, ident):
        for pending, endpoint in (self.reads, EP_IN), (self.writes, EP_OUT):
            for transfer in pending:
                if transfer[0] == ident:
                    pending.remove(transfer)
                    self.reply_bulk(endpoint, ident, transfer[1], CANCELLED, 0)
                    return

    def handle(self, kind, ident, body):
        if kind == CONTROL:
            self.control(ident, body)
        elif kind == BULK:
            head = struct.calcsize(BULK_HEADER)
            endpoint, _, low, stream, high = struct.unpack(BULK_HEADER, body[:head])
            length = high << 16 | low
            if endpoint == EP_IN:
                self.reads.append((ident, stream, length))
            else:
                self.writes.append([ident, stream, length, body[head:]])
        elif kind == CANCEL:
            self.cancel(ident)
        elif kind == RESET:
            self.reads.clear()
            self.writes.clear()
        elif kind == SET_CONFIGURATION:
            self.send(CONFIGURATION_STATUS, ident, bytes([SUCCESS, body[0]]))
        elif kind == GET_CONFIGURATION:
            self.send(CONFIGURATION_STATUS, ident, bytes([SUCCESS, 1]))
        elif kind in (SET_ALT, GET_ALT):
            self.send(ALT_STATUS, ident, bytes([SUCCESS, body[0], 0]))

    def write_terminal(self):
        # A transfer is answered only once the terminal has taken it all, as a
        # device refuses data it has no room for.
        while self.writes:
            ident, stream, length, data = self.writes[0]
            try:
                self.writes[0][3] = data = data[os.write(self.terminal, data):] if data else data
            except BlockingIOError:
                return
            if data:
                return
            self.writes.pop(0)
            self.reply_written(ident, stream, length)

    def reply_written(self, ident, stream, length):
        self.reply_bulk(EP_OUT, ident, stream, SUCCESS, length)

    def wants_terminal(self):
        return self.reads

    def work(self):
        """Do what is due. Returns how long until more is, in s, or None."""
        return None

    def read_terminal(self):
        ident, stream, length = self.reads[0]
        try:
            data = os.read(self.terminal, length)
        except OSError as e:
            if e.errno in (errno.EAGAIN, errno.EIO):
                return
            raise
        self.reads.pop(0)
        self.reply_bulk(EP_IN, ident, stream, SUCCESS, len(data), data)

    def run(self):
        while True:
            while packet := self.packet():
                self.handle(*packet)
            readable = [self.sock] + ([self.terminal] if self.wants_terminal() else [])
            writable = [self.terminal] if self.writes else []
            readable, writable, _ = select.select(readable, writable, [], self.work())
            if writable:
                self.write_terminal()
            if self.terminal in readable:
                self.read_terminal()
            if self.sock in readable:
                self.receive()


class HidDevice(Device):
    interface_class = b"\x03"

    def __init__(self, *args, drop):
        self.receiving = False  # the machine is reading reports
        self.waiting = b""  # from the terminal, for the next reports
        self.next_report = 0  # when the next one may go
        self.drop = drop
        self.counts = {EP_IN: 0, EP_OUT: 0}
        super().__init__(*args)

    def endpoints(self):
        number = self.descriptors.bulk_interface
        keys = [(EP_KEYS, TYPE_INTERRUPT, 8, 0)] if number else []
        return keys + [(EP_OUT, TYPE_INTERRUPT, REPORT, number),
                       (EP_IN, TYPE_INTERRUPT, REPORT, number)]

    def dropped(self, endpoint):
        self.counts[endpoint] += 1
        return self.drop and self.counts[endpoint] % self.drop == 0

    def handle(self, kind, ident, body):
        if kind == INTERRUPT:
            head = struct.calcsize(INTERRUPT_HEADER)
            endpoint, _, length = struct.unpack(INTERRUPT_HEADER, body[:head])
            self.writes.append([ident, endpoint, length,
                                b"" if self.dropped(EP_OUT) else body[head:]])
        elif kind in (START_INTERRUPT, STOP_INTERRUPT):
            if body[0] == EP_IN:
                self.receiving = kind == START_INTERRUPT
            self.send(INTERRUPT_STATUS, ident, bytes([SUCCESS, body[0]]))
        else:
            if kind == RESET:
                self.receiving = False
            super().handle(kind, ident, body)

    def reply_written(self, ident, endpoint, length):
        self.send(INTERRUPT, ident, struct.pack(INTERRUPT_HEADER, endpoint, SUCCESS, length))

    def report_ready(self):
        # Zeros may only follow a frame, which ends in one, so the rest of a
        # frame is waited for.
        return len(self.waiting) >= REPORT or self.waiting.endswith(b"\0")

    def send_report(self):
        # Linux and Windows both refuse a report that isn't full.
        report = self.waiting[:REPORT].ljust(REPORT, b"\0")
        self.waiting = self.waiting[REPORT:]
        self.next_report = time.monotonic() + REPORT_INTERVAL
        if not self.dropped(EP_IN):
            self.send(INTERRUPT, self.counts[EP_IN], struct.pack(
                INTERRUPT_HEADER, EP_IN, SUCCESS, len(report)) + report)

    def wants_terminal(self):
        return self.receiving and not self.report_ready()

    def read_terminal(self):
        try:
            self.waiting += os.read(self.terminal, 4096)
        except OSError as e:
            if e.errno not in (errno.EAGAIN, errno.EIO):
                raise

    def work(self):
        """Send a report if it is time. Returns how long until the next, in s."""
        if not self.receiving or not self.report_ready():
            return None
        left = self.next_report - time.monotonic()
        if left > 0:
            return left
        self.send_report()
        return 0


def connect(address):
    host, colon, port = address.rpartition(":")
    for _ in range(300):  # 30 s for QEMU to start
        try:
            if colon:
                sock = socket.create_connection((host, int(port)))
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            else:
                sock = socket.socket(socket.AF_UNIX)
                sock.connect(address)
            return sock
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.1)
    raise SystemExit(f"{address}: no QEMU there")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--hid", action="store_true")
    parser.add_argument("--drop", type=int, default=0)
    parser.add_argument("--composite", action="store_true")
    # pid.codes' product for tests: https://pid.codes/1209/0001/
    parser.add_argument("--id", default="1209:0001")
    parser.add_argument("qemu")
    parser.add_argument("link")
    args = parser.parse_args()
    vendor, product = (int(part, 16) for part in args.id.split(":"))
    master, slave = os.openpty()  # the terminal end stays open between users
    tty.setraw(master)
    tty.setraw(slave)
    os.set_blocking(master, False)
    if os.path.lexists(args.link):
        os.unlink(args.link)
    os.symlink(os.ttyname(slave), args.link)
    descriptors = (HidDescriptors if args.hid else Descriptors)(
        vendor, product, args.composite)
    options = {"drop": args.drop} if args.hid else {}
    device = (HidDevice if args.hid else Device)(
        connect(args.qemu), master, descriptors, vendor, product, **options)
    print("ready", flush=True)
    device.run()


main()
