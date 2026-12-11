#!/usr/bin/env python3
"""
push-root.py - stream a disk image into komodo's RAM over USB.

The phone runs the kernel with rd=usbroot0: it takes over the DWC3 that ABL
used for fastboot, re-enumerates as a vendor-class device (1209:0002) and
waits for an image, which it then publishes as /dev/md0 and mounts as root.

Wire format: a 16-byte header, then the image as a raw byte stream.

    offset 0  4 bytes   magic "KROT"
    offset 4  4 bytes   reserved, zero
    offset 8  8 bytes   image length, little-endian uint64

Only the standard library is used; libusb-1.0 is loaded through ctypes, so
nothing has to be pip-installed.

The same connection carries the kernel console back on endpoint 0x81, which is
how anything gets read out of this phone as text instead of photographed off
its screen. The device starts 64 KiB behind in its console ring, so the log you
get here includes everything printed long before USB existed.

    ./push-root.py <image>                 push an image
    ./push-root.py --wait <image>          wait for the phone to show up first
    ./push-root.py --log boot.txt <image>  ...and save the console to a file
    ./push-root.py --wait --log-only       no image: just read the console
                                           (this is how the touch bring-up and
                                           any failed boot are read)
    ./push-root.py --no-follow <image>     stop reading soon after the push

After the push it keeps streaming the console until Ctrl-C, because that is when
the interesting part happens: mounting the container, stage0, launchd,
SpringBoard. Everything is already in the --log file as it arrives, so a panic
after this point still leaves the whole story on disk.
"""

import ctypes
import ctypes.util
import os
import re
import sys
import time

VID, PID = 0x1209, 0x0002
EP_OUT = 0x01
EP_IN = 0x81            # kernel console comes back on this one
CHUNK = 1 << 20          # must not exceed the device's LDR_CHUNK
MAGIC = b"KROT"

LIBUSB_SUCCESS = 0
LIBUSB_ERROR_TIMEOUT = -7
LIBUSB_ERROR_NO_DEVICE = -4


def load_libusb():
    name = ctypes.util.find_library("usb-1.0") or "libusb-1.0.so.0"
    try:
        lib = ctypes.CDLL(name)
    except OSError as exc:
        sys.exit("cannot load libusb-1.0 (%s): %s" % (name, exc))
    lib.libusb_init.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
    lib.libusb_exit.argtypes = [ctypes.c_void_p]
    lib.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p
    lib.libusb_open_device_with_vid_pid.argtypes = [
        ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint16]
    lib.libusb_close.argtypes = [ctypes.c_void_p]
    lib.libusb_claim_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_release_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_detach_kernel_driver.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_kernel_driver_active.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_bulk_transfer.argtypes = [
        ctypes.c_void_p, ctypes.c_ubyte, ctypes.c_void_p, ctypes.c_int,
        ctypes.POINTER(ctypes.c_int), ctypes.c_uint]
    lib.libusb_control_transfer.argtypes = [
        ctypes.c_void_p, ctypes.c_ubyte, ctypes.c_ubyte, ctypes.c_uint16,
        ctypes.c_uint16, ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint]
    lib.libusb_strerror.restype = ctypes.c_char_p
    lib.libusb_strerror.argtypes = [ctypes.c_int]
    return lib


def err(lib, code):
    return lib.libusb_strerror(code).decode("ascii", "replace")


def open_phone(lib, ctx, wait_seconds):
    deadline = time.time() + wait_seconds
    announced = False
    while True:
        handle = lib.libusb_open_device_with_vid_pid(ctx, VID, PID)
        if handle:
            return ctypes.c_void_p(handle)
        if time.time() >= deadline:
            return None
        if not announced:
            print("waiting for %04x:%04x (boot the phone with rd=usbroot0)..."
                  % (VID, PID))
            announced = True
        time.sleep(0.5)


class LogSink(object):
    """The kernel console, arriving on the bulk IN endpoint.

    Until this existed the only way to read anything out of the phone was to
    photograph its screen: one screenful per boot, earlier lines already
    scrolled off, and no way to search or quote it. The device streams its whole
    console ring here instead, starting 64 KiB behind, so this picks up
    everything printed long before USB came up.
    """

    def __init__(self, lib, handle, path=None, echo=True):
        self.lib = lib
        self.handle = handle
        self.echo = echo
        self.fh = open(path, "wb") if path else None
        # A sidecar with ONE HOST TIMESTAMP PER CONSOLE LINE, next to the raw
        # log, which stays byte-exact because everything else greps it.
        #
        # This exists to answer a question the raw log cannot: the phone resets
        # itself and we need to know whether the kernel went quiet BEFORE the
        # device left the bus, or whether the two happened together. Console
        # text alone cannot say -- the console is the thing that goes quiet. So
        # the sidecar also records, once per second of silence, what libusb
        # says about the device: rc=-7 (timeout) means it is still enumerated
        # and simply has nothing to send, rc=-4 means it is gone. Two silent
        # seconds at rc=-7 and a reset after them is a stalled kernel; a
        # disconnect right behind the last line is an instant kill.
        self.sfh = open(path + ".ts", "w") if path else None
        self.sbuf = ""
        self.last_data = None           # host time of the last byte received
        self.last_rc = None             # rc of the last transfer attempted
        self.gone = False               # device answered NO_DEVICE
        self.silence_noted = 0.0        # seconds of silence already reported
        self.probes = 0                 # alive-probes issued in this silence
        self.buf = (ctypes.c_ubyte * 16384)()
        self.total = 0
        self.partial = b""
        # Everything seen so far, as text, so the caller can ASK the phone
        # things instead of hoping. The only consumer today is the buffer-size
        # check before the push, and the boot log is a few tens of KiB.
        self.text = ""
        self.net = None                 # NetBridge, when the phone's network goes to a TAP

    def drain(self, timeout_ms=100, budget=64, seconds=None):
        """Read what is waiting. Returns the number of bytes taken.

        Keep reading until a transfer comes back empty (the device has nothing
        more right now) or the budget runs out. Note what is NOT here: the
        usual "a short packet means end of data" break. The device sends at
        most UD_FRAME_MAX = 2048 bytes per transfer while this buffer is 16 KiB,
        so EVERY read is short and that break would have made every drain() stop
        after a single 2 KiB chunk, whatever the budget said. The console is
        seeded 64 KiB behind on purpose; reading 2 KiB of it would have thrown
        away exactly the boot history this channel exists to recover.
        """
        got = 0
        # seconds: stop after that long whatever is still coming. The kernel
        # prints a TICK line four times a second, so "until a read comes back
        # empty" never happens with a 400 ms timeout, and the first drain ran
        # its whole budget: 256 reads, 56 s of every boot spent before the
        # image was even announced (m32: configured at 99 s, announced at 156).
        until = time.time() + seconds if seconds else None
        for _ in range(budget):
            if until is not None and time.time() >= until:
                break
            n = ctypes.c_int(0)
            rc = self.lib.libusb_bulk_transfer(
                self.handle, EP_IN, self.buf, len(self.buf),
                ctypes.byref(n), timeout_ms)
            self.last_rc = rc
            if rc != LIBUSB_SUCCESS and rc != LIBUSB_ERROR_TIMEOUT:
                # Used to break without a word, which is why no run ever
                # recorded the moment the phone left the bus.
                if rc == LIBUSB_ERROR_NO_DEVICE:
                    self.gone = True
                self._stamp_note("device left the bus, libusb rc=%d" % rc)
                break
            if n.value == 0:
                break
            data = bytes(bytearray(self.buf[:n.value]))
            if data[:4] == b"TNET" and self.net is not None:
                self.net.from_phone(data)
                continue
            got += len(data)
            self.total += len(data)
            self.text += data.decode("utf-8", "replace")
            if len(self.text) > 1 << 20:
                self.text = self.text[-(1 << 19):]
            self.last_data = time.time()
            self.silence_noted = 0.0
            self.probes = 0
            if self.fh:
                self.fh.write(data)
                self.fh.flush()
            self._stamp(data)
            if self.echo:
                self._echo(data)
        return got

    def _stamp(self, data):
        """One line per console line, prefixed with the host clock."""
        if self.sfh is None:
            return
        self.sbuf += data.decode("utf-8", "replace")
        if "\n" not in self.sbuf:
            return
        head, self.sbuf = self.sbuf.rsplit("\n", 1)
        now = time.time()
        for line in head.split("\n"):
            self.sfh.write("%.3f %s\n" % (now, line.rstrip("\r")))
        self.sfh.flush()

    def _stamp_note(self, text):
        if self.sfh is None:
            return
        # Префикс HOST: обязателен. Без него строки самопроверки iOS
        # ("-- writable filesystem --") выглядели ровно как наши пометки, и
        # разборщик считал их своими.
        self.sfh.write("%.3f -- HOST: %s --\n" % (time.time(), text))
        self.sfh.flush()

    def note_silence(self):
        """Call while idle: reports each whole second of silence, with the rc.

        The rc is the point. It separates "the kernel stopped printing" from
        "the phone stopped existing", and those two lead to different places.
        """
        if self.last_data is None:
            return
        quiet = time.time() - self.last_data
        if quiet - self.silence_noted >= 1.0:
            self.silence_noted = quiet
            self._stamp_note("silent %.1f s, libusb rc=%s" % (quiet, self.last_rc))

    def quiet_for(self):
        """Сколько секунд не приходило ни одного байта."""
        return 0.0 if self.last_data is None else time.time() - self.last_data

    def probe_alive(self):
        """Спросить устройство управляющим запросом -- отвечает ли ПРОГРАММА.

        Это и есть разделитель двух миров. Заезд m16 показал, что консоль
        замолкает за 2,14 с до того, как телефон уходит с шины, и что всё это
        время устройство на шине остаётся (bulk-чтение возвращает -7, таймаут, а
        не -4). Но NAK на bulk-чтении выдаёт сам контроллер, поэтому молчание
        не отличает "встал процессор" от "умер только наш передатчик".

        GET_DESCRIPTOR отличает: пакет SETUP контроллер отдаёт программе, и
        дескриптор собирает наш гаджет в ядре. Ответ -> ядро живо, умер канал.
        Таймаут -> процессор встал.

        Запрос стандартный, такой же хост делает при подключении, и посылается
        он только после начала тишины -- живой поток не трогаем.
        """
        if self.handle is None or self.gone:
            return None
        buf = (ctypes.c_ubyte * 18)()
        rc = self.lib.libusb_control_transfer(
            self.handle, 0x80, 0x06, 0x0100, 0, buf, 18, 200)
        self.probes += 1
        if rc > 0:
            what = "ok, %d байт -- ЯДРО ОТВЕЧАЕТ, умер только канал" % rc
        elif rc == LIBUSB_ERROR_NO_DEVICE:
            # Не путать с зависанием: телефон уже ушёл с шины, спрашивать некого.
            self.gone = True
            what = "rc=%d -- устройства уже нет, опрос ничего не говорит" % rc
        else:
            what = "rc=%d -- ответа нет при живом устройстве: процессор встал" % rc
        self._stamp_note("probe #%d after %.3f s of silence: GET_DESCRIPTOR -> %s"
                         % (self.probes, self.quiet_for(), what))
        return rc

    def _echo(self, data):
        # Only print whole lines, so the progress line and the log do not
        # interleave mid-word.
        self.partial += data
        if b"\n" not in self.partial:
            return
        head, self.partial = self.partial.rsplit(b"\n", 1)
        sys.stdout.write("\n")
        sys.stdout.write(head.decode("utf-8", "replace"))
        sys.stdout.write("\n")
        sys.stdout.flush()

    def close(self):
        if self.sfh is not None:
            if self.sbuf:
                self.sfh.write("%.3f %s\n" % (time.time(), self.sbuf.rstrip("\r")))
                self.sbuf = ""
            quiet = (time.time() - self.last_data) if self.last_data else -1.0
            self._stamp_note("stopped reading; last byte %.3f s ago; "
                             "device %s; last rc=%s"
                             % (quiet, "gone" if self.gone else "still on the bus",
                                self.last_rc))
            self.sfh.close()
            self.sfh = None
        if self.partial:
            sys.stdout.write("\n" + self.partial.decode("utf-8", "replace") + "\n")
            self.partial = b""
        if self.fh:
            self.fh.close()


def bulk_write(lib, handle, data, timeout_ms=20000):
    """Write every byte of data, following libusb's partial transfers."""
    buf = (ctypes.c_ubyte * len(data)).from_buffer_copy(data)
    sent_total = 0
    while sent_total < len(data):
        sent = ctypes.c_int(0)
        rc = lib.libusb_bulk_transfer(
            handle, EP_OUT,
            ctypes.byref(buf, sent_total), len(data) - sent_total,
            ctypes.byref(sent), timeout_ms)
        if rc != LIBUSB_SUCCESS:
            raise IOError("bulk write failed: %s" % err(lib, rc))
        if sent.value == 0:
            raise IOError("bulk write stalled")
        sent_total += sent.value
    return sent_total


CMD_FILE = os.environ.get("HAKIOS_CMD", "logs-phone/cmd.in")


def send_commands(log):
    """Команды для телефона: строки из CMD_FILE уходят пакетами KCMD.

    Ядро после "image complete" слушает bulk OUT (tegu_usb.c, ud_cmd_packet):
    home | lock | volup | voldown | tap X Y | swipe X0 Y0 X1 Y1 MS (промилле).
    Файл переименовывается до чтения, так что строку, дописанную в этот момент,
    не потерять: она окажется в новом файле.
    """
    handle = getattr(log, "handle", None)
    if handle is None or getattr(log, "gone", False) or not os.path.exists(CMD_FILE):
        return
    taken = CMD_FILE + ".sending"
    try:
        os.replace(CMD_FILE, taken)
        with open(taken) as fh:
            lines = [l.strip() for l in fh if l.strip() and not l.startswith("#")]
        os.remove(taken)
    except OSError:
        return
    for line in lines:
        try:
            bulk_write(log.lib, handle, b"KCMD" + line.encode("ascii", "replace")[:90],
                       timeout_ms=2000)
            note = "sent command '%s'" % line
        except IOError as exc:
            note = "command '%s' NOT sent: %s" % (line, exc)
        print("\n-- HOST: %s --" % note)
        if hasattr(log, "_stamp_note"):
            log._stamp_note(note)



# ---- the phone's network ---------------------------------------------------------------------------
#
# In loader mode the kernel's en2 sends its Ethernet frames over the same bulk IN pipe as the
# console, each as one transfer "TNET" len16 0 0 frame (tegu_usb.c, ud_tx_kick_locked), and takes
# frames from the host the same way on bulk OUT once the image is in (ud_net_packet). Here they go
# to and from a TAP interface the host has made for this, HAKIOS_TAP (default hak0), whose address
# is 192.168.7.1; the host routes and NATs for 192.168.7.0/24. DHCP is answered here: the phone gets
# 192.168.7.2, the router 192.168.7.1 and public DNS servers. Without the TAP this does nothing.
#
# One-time setup on the host (root):
#   ip tuntap add dev hak0 mode tap user $USER && ip addr add 192.168.7.1/24 dev hak0
#   ip link set hak0 up && nmcli dev set hak0 managed no
#   sysctl -w net.ipv4.ip_forward=1
#   iptables -t nat -A POSTROUTING -s 192.168.7.0/24 ! -d 192.168.7.0/24 -j MASQUERADE
#   iptables -I FORWARD -s 192.168.7.0/24 -j ACCEPT
#   iptables -I FORWARD -d 192.168.7.0/24 -j ACCEPT

import struct
import threading

TAP_NAME = os.environ.get("HAKIOS_TAP", "hak0")
NET_PHONE_IP = bytes([192, 168, 7, 2])
NET_HOST_IP = bytes([192, 168, 7, 1])
NET_DNS = bytes([1, 1, 1, 1, 8, 8, 8, 8])


def _ip_checksum(b):
    if len(b) % 2:
        b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return (~s) & 0xffff


class NetBridge(object):
    def __init__(self, log):
        self.log = log
        self.fd = None
        self.lock = threading.Lock()
        self.count = {"in": 0, "out": 0, "dhcp": 0, "dropped": 0}
        try:
            import fcntl
            fd = os.open("/dev/net/tun", os.O_RDWR)
            # TUNSETIFF, IFF_TAP | IFF_NO_PI
            fcntl.ioctl(fd, 0x400454ca, struct.pack("16sH", TAP_NAME.encode(), 0x0002 | 0x1000))
            self.fd = fd
        except (OSError, IOError) as exc:
            print("\n-- HOST: no network for the phone (TAP %s: %s) --" % (TAP_NAME, exc))
            return
        self.host_mac = None
        print("\n-- HOST: the phone's network goes to %s --" % TAP_NAME)
        t = threading.Thread(target=self._from_tap, daemon=True)
        t.start()

    def ready(self):
        """Only once the image is in may anything but the image go out on bulk OUT."""
        return "accepted on bulk OUT" in self.log.text or getattr(self.log, "net_ready", False)

    def _send(self, frame):
        pkt = b"TNET" + struct.pack("<HH", len(frame), 0) + frame
        if len(pkt) % 512 == 0:
            pkt += b"\0"            # a short packet ends the transfer
        with self.lock:
            bulk_write(self.log.lib, self.log.handle, pkt, timeout_ms=1000)

    def _from_tap(self):
        while True:
            try:
                frame = os.read(self.fd, 2048)
            except OSError:
                return
            if self.log.gone:
                return
            if not self.ready():
                self.count["dropped"] += 1
                continue
            try:
                self._send(frame)
                self.count["out"] += 1
            except IOError:
                self.count["dropped"] += 1

    def from_phone(self, data):
        if self.fd is None or len(data) < 8:
            return
        flen = struct.unpack("<H", data[4:6])[0]
        frame = data[8:8 + flen]
        if len(frame) != flen or flen < 14:
            return
        self.log.net_ready = True
        self.count["in"] += 1
        if self._dhcp(frame):
            return
        try:
            os.write(self.fd, frame)
        except OSError:
            self.count["dropped"] += 1

    def _dhcp(self, frame):
        if frame[12:14] != b"\x08\x00" or frame[23] != 17:
            return False
        ihl = 4 * (frame[14] & 0xf)
        udp = 14 + ihl
        if len(frame) < udp + 8 + 240 or frame[udp + 2:udp + 4] != b"\x00\x43":
            return False
        req = frame[udp + 8:]
        if req[0] != 1 or req[236:240] != b"\x63\x82\x53\x63":
            return False
        kind, i = 0, 240
        while i + 1 < len(req) and req[i] != 255:
            if req[i] == 0:
                i += 1
                continue
            if req[i] == 53:
                kind = req[i + 2]
            i += 2 + req[i + 1]
        if kind not in (1, 3):
            return True
        reply_kind = 2 if kind == 1 else 5
        server_mac = bytes([0x02, 0x68, 0x6b, 0x30, 0x00, 0x01])
        bootp = bytearray(240)
        bootp[0:4] = b"\x02\x01\x06\x00"
        bootp[4:8] = req[4:8]
        bootp[10:12] = req[10:12]
        bootp[16:20] = NET_PHONE_IP
        bootp[20:24] = NET_HOST_IP
        bootp[28:44] = req[28:44]
        bootp[236:240] = b"\x63\x82\x53\x63"
        opts = bytes([53, 1, reply_kind]) + bytes([54, 4]) + NET_HOST_IP
        opts += bytes([51, 4]) + struct.pack("!I", 86400)
        opts += bytes([1, 4, 255, 255, 255, 0]) + bytes([3, 4]) + NET_HOST_IP
        opts += bytes([6, len(NET_DNS)]) + NET_DNS + bytes([255])
        payload = bytes(bootp) + opts
        payload += b"\0" * max(0, 300 - len(payload))
        udph = struct.pack("!HHHH", 67, 68, 8 + len(payload), 0)
        iph = bytearray(struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + 8 + len(payload), 0, 0, 64, 17, 0,
                                    NET_HOST_IP, b"\xff\xff\xff\xff"))
        iph[10:12] = struct.pack("!H", _ip_checksum(bytes(iph)))
        eth = bytes(req[28:34]) + server_mac + b"\x08\x00"
        try:
            self._send(eth + bytes(iph) + udph + payload)
        except IOError:
            return True
        self.count["dhcp"] += 1
        note = "DHCP %s answered: phone 192.168.7.2, router 192.168.7.1" % ("discover" if kind == 1 else "request")
        print("\n-- HOST: %s --" % note)
        self.log._stamp_note(note)
        return True


def follow(log, log_path):
    """Читать консоль, пока телефон не уйдёт с шины. Возвращает причину остановки.

    Раньше этот цикл стоял в main() ДВАЖДЫ -- в ветке --log-only и в основной --
    слово в слово. Из-за этого правка, добавившая остановку по исчезновению
    устройства, легла только в первую копию: заезд m16 намотал 1869 записей
    "устройства нет" и читал пустоту ещё минуту после сброса, а строк
    `-- silent ... --`, ради которых всё и делалось, не записал ни одной,
    потому что в рабочей копии цикла note_silence() никто не вызывал. Теперь
    копия одна, и тест (test-logsink.py) гоняет именно её.
    """
    try:
        while True:
            send_commands(log)
            if log.drain(timeout_ms=100, budget=256) == 0:
                log.note_silence()
                # Первый опрос через 0,3 с тишины, дальше раз в 0,5 с, не больше
                # шести: столько с запасом покрывает двухсекундное окно m16.
                if log.probes < 6 and log.quiet_for() >= 0.3 + 0.5 * log.probes:
                    log.probe_alive()
                if log.gone:
                    print("\nтелефон ушёл с шины (сброс)%s"
                          % ((" -- подробности в %s.ts" % log_path) if log_path else ""))
                    return "gone"
                time.sleep(0.05)
    except KeyboardInterrupt:
        print("\n(остановлено)")
        return "interrupted"


def main():
    args = [a for a in sys.argv[1:]]
    wait_seconds = 0
    if "--wait" in args:
        args.remove("--wait")
        wait_seconds = 300
    log_only = "--log-only" in args
    if log_only:
        args.remove("--log-only")
    no_follow = "--no-follow" in args
    if no_follow:
        args.remove("--no-follow")
    log_path = None
    if "--log" in args:
        i = args.index("--log")
        try:
            log_path = args[i + 1]
        except IndexError:
            sys.exit("--log needs a filename")
        del args[i:i + 2]
    if log_only:
        if args:
            sys.exit("--log-only takes no image")
        path, size = None, 0
    else:
        if len(args) != 1:
            sys.exit(__doc__.strip())
        path = args[0]
        if not os.path.isfile(path):
            sys.exit("no such file: %s" % path)
        size = os.path.getsize(path)

    lib = load_libusb()
    ctx = ctypes.c_void_p()
    rc = lib.libusb_init(ctypes.byref(ctx))
    if rc != LIBUSB_SUCCESS:
        sys.exit("libusb_init: %s" % err(lib, rc))

    handle = open_phone(lib, ctx, wait_seconds)
    if handle is None:
        lib.libusb_exit(ctx)
        sys.exit("device %04x:%04x not found. Is the phone booted with "
                 "rd=usbroot0, and do you have permission (udev/root)?" % (VID, PID))

    if lib.libusb_kernel_driver_active(handle, 0) == 1:
        lib.libusb_detach_kernel_driver(handle, 0)
    rc = lib.libusb_claim_interface(handle, 0)
    if rc != LIBUSB_SUCCESS:
        lib.libusb_close(handle)
        lib.libusb_exit(ctx)
        sys.exit("claim interface 0: %s (try sudo, or install udev rules)" % err(lib, rc))

    log = LogSink(lib, handle, log_path)
    if os.environ.get("HAKIOS_NET", "1") != "0":
        log.net = NetBridge(log)
    try:
        # Before anything else: the boot log so far. If the push then fails,
        # or never starts, this is still the whole story up to this moment --
        # which is exactly what used to require a photograph.
        print("--- kernel log from the phone ---")
        # 64 KiB of backlog at 2 KiB a transfer needs ~32 reads, not one.
        log.drain(timeout_ms=400, budget=256, seconds=None if log_only else 3)

        if log_only:
            print("\n(streaming the console; Ctrl-C to stop)")
            follow(log, log_path)
            return

        # The phone prints how much memory it actually got for the image, and
        # refuses an image larger than that the instant the header arrives --
        # but by then the host has committed to the push, and with the real
        # iOS that is seven minutes spent to be told no. The number is already
        # in the backlog we just drained, so read it and answer here instead.
        # Two shapes, because the one-off startup line scrolls out of the
        # phone's 64 KiB console ring while it waits, and the periodic status
        # line does not. Run 7 was lost to looking only for the first one.
        reserved = (re.findall(r"\((\d+) MiB reserved\)", log.text) or
                    re.findall(r"TEGU USBROOT: (\d+) MiB reserved", log.text))
        if reserved:
            cap = int(reserved[-1]) << 20
            if size > cap:
                print("\nтелефон зарезервировал %d МиБ, а образ %d МиБ -- он его не примет."
                      % (cap >> 20, size >> 20))
                print("Телефон не смог выделить столько памяти, сколько просили"
                      " (usbrootmb в build-usbroot.sh). Ничего не отправлено.")
                raise SystemExit(1)
            print("\nтелефон зарезервировал %d МиБ, образ %d МиБ -- влезает"
                  % (cap >> 20, size >> 20))

        print("\npushing %s (%.2f GiB) to %04x:%04x" % (path, size / 2 ** 30, VID, PID))
        header = MAGIC + b"\0\0\0\0" + size.to_bytes(8, "little")
        started = time.time()
        bulk_write(lib, handle, header)
        done = 0
        with open(path, "rb") as fh:
            while done < size:
                block = fh.read(CHUNK)
                if not block:
                    raise IOError("file ended early at %d of %d bytes" % (done, size))
                bulk_write(lib, handle, block)
                done += len(block)
                elapsed = time.time() - started
                rate = done / elapsed / 2 ** 20 if elapsed > 0 else 0
                print("\r  %6.1f / %6.1f MiB  %5.1f MiB/s" %
                      (done / 2 ** 20, size / 2 ** 20, rate), end="", flush=True)
                # A short, cheap peek between blocks keeps the log close to
                # live without measurably slowing the transfer.
                log.drain(timeout_ms=5, budget=4)
        print("\ndone in %.0f s - watch the phone for 'image complete'" %
              (time.time() - started))
        # Everything worth reading happens AFTER this point: mounting the
        # container, stage0, launchd, SpringBoard. The kernel keeps streaming
        # its console on 0x81 for as long as ud_thread runs, so keep reading
        # until the user stops us -- an earlier version gave up after ~10 s and
        # would have thrown away exactly the part of the log the push exists to
        # reach. --no-follow restores the old behaviour.
        if no_follow:
            for _ in range(20):
                if log.drain(timeout_ms=500, budget=256) == 0:
                    break
        else:
            print("\n--- следим за консолью (Ctrl-C чтобы выйти) ---")
            follow(log, log_path)
    except IOError as exc:
        print("\nfailed: %s" % exc)
        log.drain(timeout_ms=500, budget=256)
        raise SystemExit(1)
    finally:
        log.close()
        if log_path:
            print("\nполный лог: %s (%d байт)" % (log_path, log.total))
        lib.libusb_release_interface(handle, 0)
        lib.libusb_close(handle)
        lib.libusb_exit(ctx)


if __name__ == "__main__":
    main()
