"""Exercise two independent copies of the real transport with private fake clipboards."""
import ctypes as C
import multiprocessing as mp
import os
import socket
import struct
import sys
import threading
import time
import zlib

HOST = "127.0.0.1"
KEY = b"A0123456789BCDEF0123"
(OFF, READY, SENT, RECEIVED, LIMIT, UNREACHABLE, PORT, SKIPPED, RECOVERED, REPLACED,
 SENT_TEXT, RECEIVED_TEXT, SENT_FILES, RECEIVED_FILES, UNSUPPORTED, DECLINED) = range(16)
IMAGE, TEXT, FILES = 1, 2, 4
PREPARING, SENDING, RECEIVING, APPLYING, WAITING, DONE, HIDE = range(1, 8)


def fixture(color, large=False):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    width, height = (2048, 1400) if large else (7, 4)
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    row = b"\x00" + bytes((color, 22, 33, 164)) * width
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(row * height, 0)) + chunk(b"IEND", b""))


def peer(lib, port, pipe):
    api = C.CDLL(os.path.abspath(lib))
    api.test_listen(port)
    api.test_copy.argtypes = [C.c_char_p, C.c_size_t]
    api.test_copy.restype = C.c_void_p
    api.mi_clip_changed.argtypes = [C.c_uint64]
    api.mi_clip_configure_content.restype = api.mi_clip_disable.restype = None
    seq, image, writes, reads = 1, fixture(0), 0, 0
    competing = 0
    item_type = IMAGE
    api.mi_clip_committed.argtypes = [C.c_uint64]
    api.mi_clip_committed.restype = None
    events = []
    api.mi_clip_last_activity.restype = C.c_uint64
    api.mi_clip_preparing.argtypes = [C.c_uint64, C.c_int]
    api.mi_clip_preparing.restype = None

    @C.CFUNCTYPE(None, C.c_uint64, C.c_int, C.c_int, C.c_int, C.c_int)
    def observe(token, phase, kind, percent, result):
        # A callback must not be invoked under the transport mutex.
        watermark = api.mi_clip_last_activity()
        events.append((token, phase, kind, percent, result, watermark))

    api.mi_clip_observe.argtypes = [type(observe)]
    api.mi_clip_observe.restype = None
    api.mi_clip_observe(observe)

    @C.CFUNCTYPE(C.c_int, C.c_uint64, C.c_uint64)
    def replacement(previous, current):
        return int(previous + 1 == current == competing == seq)

    api.mi_clip_watch_replacement.argtypes = [type(replacement)]
    api.mi_clip_watch_replacement.restype = None
    writing = threading.Event()
    resume = threading.Event()
    resume.set()

    @C.CFUNCTYPE(C.c_uint64)
    def sequence():
        return seq

    @C.CFUNCTYPE(C.c_void_p, C.c_uint64, C.c_size_t, C.c_int, C.POINTER(C.c_int), C.POINTER(C.c_size_t))
    def read(expected, limit, enabled, kind, length):
        nonlocal reads
        reads += 1
        if expected != seq or not image:
            return None
        data = image
        kind[0] = item_type
        api.mi_clip_preparing(expected, item_type)
        length[0] = len(data)
        return api.test_copy(data, len(data)) if len(data) <= limit else None

    @C.CFUNCTYPE(C.c_int, C.c_uint64, C.c_int, C.c_void_p, C.c_size_t)
    def write(expected, kind, data, size):
        nonlocal seq, writes, image, item_type
        writing.set()
        resume.wait(4)
        if expected != seq or not api.mi_clip_can_write():
            return 0
        seq += 1
        writes += 1
        item_type = kind
        image = C.string_at(data, size)
        api.mi_clip_committed(seq)
        return 1

    api.mi_clip_configure_content.argtypes = [C.c_char_p, C.c_char_p, C.c_int, C.c_int,
                                      C.c_int, type(sequence), type(read), type(write)]
    while True:
        cmd, *args = pipe.recv()
        value = None
        if cmd == "watch":
            api.mi_clip_watch_replacement(replacement)
        elif cmd == "external":
            seq += 1
            competing = seq
            image = None
            api.mi_clip_changed(seq)
        elif cmd == "enable":
            dest, mb, key, *options = args
            api.mi_clip_configure_content(key, HOST.encode(), dest, mb, options[0] if options else IMAGE,
                                           sequence, read, write)
        elif cmd == "disable":
            api.mi_clip_disable()
        elif cmd == "raw":
            seq += 1
            item_type, image = args
            api.mi_clip_changed(seq)
        elif cmd == "same":
            value = (item_type, image) == tuple(args)
        elif cmd == "copy":
            seq += 1
            item_type = IMAGE
            image = fixture(*args) if args else None  # non-image, e.g. text
            api.mi_clip_changed(seq)
        elif cmd == "event":
            api.mi_clip_changed(seq)
        elif cmd == "hold":
            writing.clear()
            resume.clear()
        elif cmd == "release":
            resume.set()
        elif cmd == "matches":
            value = image == (fixture(*args) if args else None)
        elif cmd == "events":
            value = events.copy()
            if args:
                events.clear()
        elif cmd == "state":
            value = (api.mi_clip_status(), writes, reads, writing.is_set())
        elif cmd == "stop":
            api.mi_clip_disable()
            os._exit(0)
        pipe.send(value)


def reserve():
    s = socket.socket()
    s.bind((HOST, 0))
    return s


def wait(check):
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        if check():
            return
        time.sleep(.03)
    raise AssertionError("timed out waiting for " + repr([a("state"), b("state")]))


class Device:
    def __init__(self, port):
        self.port = port
        self.pipe, other = mp.Pipe()
        self.child = mp.Process(target=peer, args=(sys.argv[1], port, other), daemon=True)
        self.child.start()

    def __call__(self, *args):
        self.pipe.send(args)
        assert self.pipe.poll(8), args
        return self.pipe.recv()

    def enable(self, other, mb=30, key=KEY, kinds=IMAGE):
        self("enable", other.port, mb, key, kinds)
        def listening():
            try:
                with socket.create_connection((HOST, self.port), timeout=.2):
                    return True
            except OSError:
                return False
        wait(listening)
        assert self("state")[0] != PORT

    def stop(self):
        self.pipe.send(("stop",))
        self.child.join(3)
        assert self.child.exitcode == 0


def check_identity():
    api = C.CDLL(os.path.abspath(sys.argv[1]))
    def binding(pin, key=KEY):
        result = C.create_string_buffer(33)
        api.mi_clip_binding(result, pin, key)
        return result.value
    pin = b"B" * 64
    assert len(binding(pin)) == len(binding(b"legacy")) == 32
    assert binding(pin) == binding(pin) != binding(b"C" * 64)
    assert binding(pin) != binding(pin, b"F" * 20)
    assert not binding(b"") and not binding(b"bad") and not binding(pin, b"wrong")


def verify_transport():
    # An isolated relay introduces a transmission error. The image must
    # not appear in clear on the wire and a failed transfer cannot be pasted.
    def read_exact(sock, size):
        data = bytearray()
        while len(data) < size:
            chunk = sock.recv(size - len(data))
            assert chunk
            data.extend(chunk)
        return data

    with reserve() as relay:
        relay.listen()
        relay.settimeout(5)
        a("enable", relay.getsockname()[1], 30, KEY)
        a("copy", 10)
        with relay.accept()[0] as client, socket.create_connection((HOST, b.port), timeout=4) as server:
            client.settimeout(4)
            hello = read_exact(client, 48)
            server.sendall(hello)
            client.sendall(read_exact(server, 41))
            encrypted = read_exact(client, 16 + len(fixture(10)))
            assert b"\x89PNG\r\n\x1a\n" not in encrypted
            encrypted[-1] ^= 1
            server.sendall(encrypted)
            assert server.recv(1) == b""
    wait(lambda: a("state")[0] == UNREACHABLE)
    assert b("state")[1] == 2 and b("matches", 9, True)

    # No payload at all until the receiver authenticates the challenge.
    with reserve() as relay:
        relay.listen()
        relay.settimeout(5)
        a("enable", relay.getsockname()[1], 30, KEY)
        a("copy", 11)
        with relay.accept()[0] as client:
            client.settimeout(4)
            read_exact(client, 48)
            client.sendall(bytes(41))
            assert client.recv(1) == b""
    wait(lambda: a("state")[0] == UNREACHABLE)


def test():
    a.enable(b)
    b.enable(a)
    a("copy")
    wait(lambda: a("state")[2] == 1)
    assert a("state")[:2] == b("state")[:2] == (READY, 0)
    a("copy", 1)
    wait(lambda: a("state")[0] == SENT)
    assert b("state")[:2] == (RECEIVED, 1) and b("matches", 1)
    # Duplicate event and an immediate republication without a native marker.
    a("event")
    b("event")
    wait(lambda: b("state")[2] == 1)
    time.sleep(.15)
    assert a("state")[1:3] == (0, 2) and b("state")[1] == 1
    b("copy", 2)
    wait(lambda: b("state")[0] == SENT)
    assert a("state")[:2] == (RECEIVED, 1) and a("matches", 2)

    # A local change made while an incoming item is being decoded must win.
    b("hold")
    a("copy", 3)
    wait(lambda: b("state")[3])
    b("copy")
    b("release")
    wait(lambda: a("state")[0] == SKIPPED)
    assert b("state")[1] == 1 and b("matches")
    b("hold")
    a("copy", 4)
    wait(lambda: b("state")[3])
    b("disable")
    b("release")
    wait(lambda: a("state")[0] == UNREACHABLE)
    assert b("state")[:2] == (OFF, 1)
    a("disable")
    a("copy", 5)
    b.enable(a, 10)
    a.enable(b)
    time.sleep(.3)
    assert b("state")[:2] == (READY, 1)
    a("copy", 6, True)
    wait(lambda: a("state")[0] == LIMIT)
    assert b("state")[:2] == (LIMIT, 1)
    b("disable")
    b.enable(a, 10)
    b("copy", 7, True)
    wait(lambda: b("state")[2] >= 4 and b("state")[0] == LIMIT)
    b.enable(a, 30, b"C" * 20)
    a("copy", 8)
    wait(lambda: a("state")[0] == UNREACHABLE)
    assert b("state")[1] == 1
    b.enable(a)
    a("copy", 9, True)
    wait(lambda: a("state")[0] == SENT)
    assert b("state")[1] == 2 and b("matches", 9, True)


def test_competing_writer():
    a("disable")
    b("disable")
    b("watch")
    a.enable(b)
    b.enable(a)
    count = b("state")[1]
    a("copy", 21)
    wait(lambda: a("state")[0] == SENT and b("matches", 21))
    time.sleep(.39)
    b("external")
    wait(lambda: b("state")[0] == RECOVERED)
    assert b("matches", 21) and b("state")[1] == count + 2
    # Exactly one correction. Another external copy must not create a loop.
    b("external")
    time.sleep(.2)
    assert b("matches") and b("state")[1] == count + 2
    # A genuine local copy ends the watch even if another sync tool follows.
    a("copy", 22)
    wait(lambda: b("matches", 22))
    b("copy")
    wait(lambda: b("state")[0] == REPLACED)
    b("external")
    time.sleep(.15)
    assert b("matches") and b("state")[1] == count + 3
    # The competing representation can arrive during decoding too.
    b("hold")
    a("copy", 23)
    wait(lambda: b("state")[3])
    b("external")
    b("release")
    wait(lambda: b("state")[0] == RECOVERED)
    assert b("matches", 23)
    # A new image can immediately preempt a watch, and disabling clears it.
    a("copy", 24)
    wait(lambda: b("matches", 24))
    a("copy", 25)
    wait(lambda: b("matches", 25))
    b("disable")
    b("external")
    time.sleep(.2)
    assert b("matches") and b("state")[0] == OFF


def files(items):
    data = bytearray(struct.pack(">I", len(items)))
    for name, payload in items:
        raw = name.encode("utf-8")
        data.extend(struct.pack(">HI", len(raw), len(payload)) + raw + payload)
    return bytes(data)


def test_items():
    a("disable")
    b("disable")
    all_types = IMAGE | TEXT | FILES
    a.enable(b, kinds=all_types)
    b.enable(a, kinds=IMAGE)
    msg = "Windows → Mac\n中文 📋\n".encode()
    batch = files([("报告.txt", "你好\n".encode()), ("empty.bin", b"")])
    before = b("state")[1]
    a("raw", TEXT, msg)
    wait(lambda: a("state")[0] == DECLINED)
    assert b("state")[1] == before
    b.enable(a, kinds=all_types)
    assert b("state")[1] == before  # consent never resends a prior item
    a("raw", TEXT, msg)
    wait(lambda: a("state")[0] == SENT_TEXT)
    assert b("state")[0] == RECEIVED_TEXT and b("same", TEXT, msg)
    a_writes = a("state")[1]
    b("event")  # a third-party service strips the source marker
    time.sleep(.15)
    assert a("state")[1] == a_writes
    b("raw", TEXT, "回传\né".encode())
    wait(lambda: b("state")[0] == SENT_TEXT)
    assert a("same", TEXT, "回传\né".encode())
    a("raw", FILES, batch)
    wait(lambda: a("state")[0] == SENT_FILES)
    assert b("state")[0] == RECEIVED_FILES and b("same", FILES, batch)
    other = files([("a.bin", bytes(range(256)) * 1000)])
    b("raw", FILES, other)
    wait(lambda: b("state")[0] == SENT_FILES)
    assert a("same", FILES, other)
    # A new item can follow a screenshot immediately, during the brief
    # check for a competing image clipboard writer.
    a("copy", 29)
    wait(lambda: a("state")[0] == SENT and b("matches", 29))
    a("raw", TEXT, b"after screenshot")
    wait(lambda: a("state")[0] == SENT_TEXT and b("same", TEXT, b"after screenshot"))
    a("raw", TEXT, b"A" * (1024*1024+1))
    wait(lambda: a("state")[0] == LIMIT)
    a.enable(b, kinds=FILES)
    b.enable(a, kinds=TEXT)
    a("raw", FILES, other)
    wait(lambda: a("state")[0] == DECLINED)
    before = b("state")[1]
    a("raw", TEXT, msg)
    time.sleep(.2)
    assert b("state")[1] == before  # local send permission is independent
    b.enable(a, kinds=all_types)
    a.enable(b, kinds=all_types)
    for kind, data in [
        (TEXT, b"embedded\0null"), (TEXT, b"\xf4\x90\x80\x80"),
        (TEXT, b"\xc0\xaf"), (TEXT, b"\xed\xa0\x80"),
        (FILES, files([("../secret", b"x")])), (FILES, files([("C:\\x", b"x")])),
        (FILES, batch[:-1]), (FILES, b"\0\0\0\x21" + batch[4:]), (FILES, batch + b"x"),
        (FILES, files([("bad.", b"")])), (3, msg), (FILES, b"\0\0\0\1\0\1\xff\xff\xff\xffx")
    ]:
        reads = a("state")[2]
        a("raw", kind, data)
        wait(lambda: a("state")[2] > reads)
    time.sleep(.2)
    assert b("state")[1] == before
    b("hold")
    a("raw", FILES, batch)
    wait(lambda: b("state")[3])
    b("copy")
    b("release")
    wait(lambda: a("state")[0] == SKIPPED)
    assert b("matches")
    time.sleep(.15)
    assert b("state")[1] == before


def test_progress():
    # Slow the socket and then hold the receiver's native commit. Neither
    # computer is allowed to announce success until publication succeeds.
    a("disable")
    b("disable")
    b.enable(a, kinds=7)
    a("events", True)
    b("events", True)

    def exactly(sock, n):
        data = bytearray()
        while len(data) < n:
            chunk = sock.recv(n - len(data))
            assert chunk
            data.extend(chunk)
        return data

    b("hold")
    batch = files([("progress.bin", bytes(range(256))*4096)])
    with reserve() as relay:
        relay.listen()
        relay.settimeout(5)
        a("enable", relay.getsockname()[1], 30, KEY, 7)
        a("raw", FILES, batch)
        with relay.accept()[0] as client, socket.create_connection((HOST, b.port), timeout=4) as server:
            client.settimeout(4)
            server.sendall(exactly(client, 48))
            client.sendall(exactly(server, 41))
            data = exactly(client, 16 + len(batch))
            server.sendall(data[:16+131072])
            time.sleep(.12)
            server.sendall(data[16+131072:16+524288])
            time.sleep(.12)
            server.sendall(data[16+524288:])
            wait(lambda: b("state")[3])
            assert a("events")[-1][1] == WAITING
            assert b("events")[-1][1] == APPLYING
            b("release")
            ack = exactly(server, 17)
            assert b("events")[-1][1:5] == (DONE, FILES, -1, RECEIVED_FILES)
            assert a("events")[-1][1] == WAITING
            client.sendall(ack)
            wait(lambda: a("events")[-1][1] == DONE)
    assert a("events")[-1][4] == SENT_FILES and b("same", FILES, batch)
    for device, order in [(a, [PREPARING, SENDING, WAITING, DONE]), (b, [RECEIVING, APPLYING, DONE])]:
        events = device("events", True)
        assert list(dict.fromkeys(e[1] for e in events)) == order, events
        assert len({e[0] for e in events}) == 1
        assert all(e[0] == e[5] and e[2] == FILES for e in events)
        measured = [e[3] for e in events if e[3] >= 0]
        assert measured and measured == sorted(set(measured)) and measured[-1] <= 100
        if device == b:
            assert any(0 < p < 100 for p in measured)
    # No activity when a local clipboard event carries no supported item.
    a("copy")
    time.sleep(.1)
    assert a("events") == []
    a.enable(b, kinds=7)
    b.enable(a, kinds=IMAGE)
    a("raw", TEXT, b"declined")
    wait(lambda: a("state")[0] == DECLINED)
    wait(lambda: any(e[4] == DECLINED for e in a("events")))
    assert b("events") == []


if __name__ == "__main__":
    mp.set_start_method("spawn")
    check_identity()
    with reserve() as x, reserve() as y:
        a, b = Device(x.getsockname()[1]), Device(y.getsockname()[1])
    try:
        test()
        verify_transport()
        test_competing_writer()
        test_items()
        test_progress()
    finally:
        a.stop()
        b.stop()
    print("Activity sequencing, real byte progress, bidirectional text, file and image transport, type consent, identity, limits, echo, reconnect and stale write tests passed.")
