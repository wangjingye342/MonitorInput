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
 SENT_TEXT, RECEIVED_TEXT, SENT_FILES, RECEIVED_FILES, UNSUPPORTED, DECLINED,
 CANCELLED, NO_SPACE, UPDATE_REQUIRED, FILE_UNAVAILABLE, BATCH_LIMIT, FILE_PERMISSION,
 FILE_OFFLINE, FILE_MISSING, FILE_CHANGED, FILE_KIND, FILE_REFERENCE) = range(27)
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
    api.mi_clip_read_error.argtypes = [C.c_uint64, C.c_int]
    api.mi_clip_read_error.restype = None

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

    prompts, staged, finished = [], [], []
    offered, refuse, fail_after = None, False, None
    read_error, fail_code = None, 0
    streamed = 0
    api.mi_clip_confirm.argtypes = [C.c_uint64, C.c_int]
    api.mi_clip_confirm.restype = None

    @C.CFUNCTYPE(None, C.c_uint64, C.c_uint, C.c_uint64)
    def confirm(token, count, size):
        prompts.append((token, count, size))

    chunk_signature = (C.c_void_p, C.c_uint, C.c_uint64, C.c_void_p, C.c_size_t)

    @C.CFUNCTYPE(C.c_int, *chunk_signature)
    def read_chunk(ctx, index, offset, out, size):
        nonlocal streamed
        if fail_after is not None and streamed >= fail_after:
            return fail_code
        if not (0 < size <= 1024 * 1024):
            return 0
        C.memset(out, (index + offset // 1048576 + 3) % 256, size)
        streamed += size
        return 1

    @C.CFUNCTYPE(C.c_void_p, C.c_uint64, C.c_void_p, C.c_size_t)
    def begin(expected, buf, n):
        if expected != seq or refuse or not api.mi_clip_can_write():
            return None
        staged.append([C.string_at(buf, n), {}, expected])
        return len(staged)

    @C.CFUNCTYPE(C.c_int, *chunk_signature)
    def put_chunk(ctx, index, offset, data, n):
        offsets = staged[ctx - 1][1]
        if not (0 < n <= 1048576 and offsets.get(index, 0) == offset):
            return 0
        if C.string_at(data, n) != bytes([(index + offset // 1048576 + 3) % 256]) * n:
            return 0
        offsets[index] = offset + n
        return 1

    @C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_int)
    def finish(ctx, commit):
        nonlocal seq, writes, image, item_type
        manifest, offsets, expected = staged[ctx - 1]
        if commit:
            writing.set()
            resume.wait(4)
        publish = bool(commit and seq == expected and api.mi_clip_can_write())
        finished.append((publish, offsets))
        if publish:
            seq += 1
            writes += 1
            item_type, image = FILES, manifest
            api.mi_clip_committed(seq)
        return int(publish)

    api.mi_clip_offer_files.argtypes = [C.c_uint64, C.c_char_p, C.c_size_t, C.c_void_p, type(read_chunk)]
    api.mi_clip_confirm_handler.argtypes = [type(confirm)]
    api.mi_clip_file_sink.argtypes = [type(begin), type(put_chunk), type(finish)]
    api.mi_clip_confirm_handler.restype = api.mi_clip_file_sink.restype = None
    api.mi_clip_confirm_handler(confirm)
    api.mi_clip_file_sink(begin, put_chunk, finish)

    @C.CFUNCTYPE(C.c_uint64)
    def sequence():
        return seq

    @C.CFUNCTYPE(C.c_void_p, C.c_uint64, C.c_size_t, C.c_int, C.POINTER(C.c_int), C.POINTER(C.c_size_t))
    def read(expected, limit, enabled, kind, length):
        nonlocal reads, offered
        reads += 1
        if expected != seq or not image:
            return None
        data = image
        kind[0] = item_type
        api.mi_clip_preparing(expected, item_type)
        if read_error and read_error[0] == expected:
            _, delta, result = read_error
            api.mi_clip_read_error(expected + delta, result)
            return None
        if offered == expected:
            offered = None
            if api.mi_clip_offer_files(expected, data, len(data), None, read_chunk):
                return None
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
        elif cmd == "read_error":
            seq += 1
            item_type, delta, result = args
            read_error = seq, delta, result
            image = b"unreadable"
            api.mi_clip_changed(seq)
        elif cmd == "offer":
            seq += 1
            item_type, offered, streamed = FILES, seq, 0
            image, fail_after, *failure = args
            fail_code = failure[0] if failure else 0
            api.mi_clip_changed(seq)
        elif cmd == "confirm":
            api.mi_clip_confirm(*args)
        elif cmd == "refuse":
            refuse = args[0]
        elif cmd == "files":
            value = (prompts.copy(), streamed, len(staged), finished.copy())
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


def read_exact(sock, size):
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        assert chunk
        data.extend(chunk)
    return data


def verify_transport():
    # An isolated relay introduces a transmission error. The image must
    # not appear in clear on the wire and a failed transfer cannot be pasted.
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

    b("hold")
    batch = files([("progress.bin", bytes(range(256))*4096)])
    with reserve() as relay:
        relay.listen()
        relay.settimeout(5)
        a("enable", relay.getsockname()[1], 30, KEY, 7)
        a("raw", FILES, batch)
        with relay.accept()[0] as client, socket.create_connection((HOST, b.port), timeout=4) as server:
            client.settimeout(4)
            server.sendall(read_exact(client, 48))
            client.sendall(read_exact(server, 41))
            data = read_exact(client, 16 + len(batch))
            server.sendall(data[:16+131072])
            time.sleep(.12)
            server.sendall(data[16+131072:16+524288])
            time.sleep(.12)
            server.sendall(data[16+524288:])
            wait(lambda: b("state")[3])
            assert a("events")[-1][1] == WAITING
            assert b("events")[-1][1] == APPLYING
            b("release")
            ack = read_exact(server, 17)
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


def test_source_errors():
    a.enable(b, kinds=7)
    b.enable(a, kinds=7)
    before = b("state")[:2]
    for kind in (FILES, IMAGE):
        for code in (FILE_PERMISSION, FILE_OFFLINE, FILE_MISSING, FILE_CHANGED, FILE_KIND, FILE_REFERENCE):
            a("events", True)
            a("read_error", kind, 0, code)
            wait(lambda: any(e[1:5] == (DONE, kind, -1, code) for e in a("events")))
            assert a("state")[0] == code
    # Stale callbacks, text and unrelated result codes must not post file
    # errors, report false success or send any bytes to the peer.
    for kind, delta, code in [(FILES, -1, FILE_CHANGED), (IMAGE, 0, SENT), (TEXT, 0, FILE_KIND)]:
        a("events", True)
        a("read_error", kind, delta, code)
        wait(lambda: any(e[1] == HIDE for e in a("events")))
        assert a("state")[0] == FILE_REFERENCE
    assert b("state")[:2] == before


def test_file_offers():
    a("disable")
    b("disable")
    a.enable(b, mb=10, kinds=7)
    b.enable(a, mb=10, kinds=7)
    mb = 1024 * 1024

    def manifest(first, second):
        items = [("报告.txt".encode(), first), (b"two.txt", second), (b"empty.txt", 0)]
        return struct.pack(">I", 3) + b"".join(struct.pack(">HI", len(name), n) + name for name, n in items)

    def request(device, data, fail_after=None, fail_code=0):
        count = len(device("files")[0])
        device("offer", data, fail_after, fail_code)
        wait(lambda: len(device("files")[0]) > count)
        return device("files")[0][-1]

    def done(device, token, code):
        wait(lambda: any(e[0] == token and e[1] == DONE and e[4] == code for e in device("events")))

    before = b("state")[1]
    large = manifest(25 * mb, 25 * mb + 1)
    token, count, total = request(a, large)
    assert (count, total) == (3, 50 * mb + 1)
    assert a("files")[1] == b("files")[2] == 0
    a("confirm", token, False)
    a("confirm", token, True)
    done(a, token, CANCELLED)
    assert a("files")[1] == b("files")[2] == 0

    # A later copy, disabling the session, stale replies or timeout never authorize another offer.
    token2, *_ = request(a, large)
    a("confirm", token, True)
    a("copy")
    done(a, token2, CANCELLED)
    token3, *_ = request(a, large)
    a("disable")
    a("confirm", token3, True)
    a.enable(b, mb=10, kinds=7)
    token4, *_ = request(a, large)
    done(a, token4, CANCELLED)
    assert a("files")[1] == b("files")[2] == 0

    # An incoming clipboard replaces the outgoing offer. Its result must
    # stay visible even when the older prompt is cancelled asynchronously.
    token, *_ = request(a, large)
    b("raw", TEXT, b"newer")
    wait(lambda: b("state")[0] == SENT_TEXT and a("same", TEXT, b"newer"))
    a("confirm", token, True)
    time.sleep(.15)
    assert a("state")[0] == RECEIVED_TEXT and a("files")[1] == 0

    # The receiver checks its available space before the first read of file data.
    b("refuse", True)
    token, *_ = request(a, large)
    a("confirm", token, True)
    done(a, token, NO_SPACE)
    assert a("files")[1] == b("files")[2] == 0
    b("refuse", False)
    b.enable(a, kinds=IMAGE)
    token, *_ = request(a, large)
    a("confirm", token, True)
    done(a, token, DECLINED)
    assert a("files")[1] == b("files")[2] == 0
    b.enable(a, mb=10, kinds=7)

    # A disappearing source aborts the staged batch including already received chunks.
    token, *_ = request(a, large, mb)
    a("confirm", token, True)
    done(a, token, FILE_UNAVAILABLE)
    wait(lambda: len(b("files")[3]) == 1)
    assert b("files")[3][0][0] is False and b("state")[1] == before
    # The sender retains specific native diagnostics after approval; the
    # receiver only sees an interrupted transfer and rolls back its files.
    for failure, code in [(-FILE_PERMISSION, FILE_PERMISSION), (-FILE_CHANGED, FILE_CHANGED),
                          (-SENT_FILES, FILE_UNAVAILABLE), (-2**31, FILE_UNAVAILABLE)]:
        count = len(b("files")[3])
        token, *_ = request(a, large, mb, failure)
        a("confirm", token, True)
        done(a, token, code)
        wait(lambda: len(b("files")[3]) == count + 1 and b("state")[0] == UNREACHABLE)
        assert not b("files")[3][-1][0] and b("state")[1] == before

    # 50 MiB of actual file data is automatic even with header overhead and lower image caps.
    count = len(a("files")[0])
    exact = manifest(30 * mb, 20 * mb)
    a("offer", exact, None)
    wait(lambda: a("state")[0] == SENT_FILES and b("same", FILES, exact))
    assert len(a("files")[0]) == count
    assert b("files")[3][-1] == (True, {0: 30 * mb, 1: 20 * mb})
    assert b("state")[1] == before + 1
    # Different permissions in the other direction. A positive choice is bound to this token only.
    token, *_ = request(b, large)
    b("confirm", token, True)
    done(b, token, SENT_FILES)
    assert a("files")[3] == [(True, {0: 25 * mb, 1: 25 * mb + 1})]
    assert a("same", FILES, large)
    b("hold")
    token, *_ = request(a, large)
    a("confirm", token, True)
    wait(lambda: b("state")[3])
    b("copy")
    b("release")
    done(a, token, SKIPPED)
    assert not b("files")[3][-1][0] and b("matches")

    # While the pill is pending there must not even be a connection. A
    # legacy peer that closes after the hello must receive no file data.
    with reserve() as relay:
        relay.listen()
        a("enable", relay.getsockname()[1], 10, KEY, FILES)
        token, *_ = request(a, large)
        relay.settimeout(.15)
        try:
            relay.accept()
            raise AssertionError("contacted the peer before confirmation")
        except socket.timeout:
            pass
        relay.settimeout(5)
        a("confirm", token, True)
        with relay.accept()[0] as client:
            assert read_exact(client, 48)[:4] == b"MIF2"
        done(a, token, UPDATE_REQUIRED)
        assert a("files")[1] == 0

        # Transport damage on the second chunk must discard the first
        # chunk as well. The previous native clipboard remains untouched.
        token, *_ = request(a, large)
        a("confirm", token, True)
        with relay.accept()[0] as client, socket.create_connection((HOST, b.port), timeout=4) as server:
            client.settimeout(4)
            server.sendall(read_exact(client, 48))
            client.sendall(read_exact(server, 41))
            names = read_exact(client, 16 + len(large))
            assert b"two.txt" not in names
            server.sendall(names)
            client.sendall(read_exact(server, 17))
            server.sendall(read_exact(client, 16 + mb))
            buf = read_exact(client, 16 + mb)
            buf[-1] ^= 1
            server.sendall(buf)
            wait(lambda: b("files")[3][-1] == (False, {0: mb}))
            assert b("matches")
        done(a, token, UNREACHABLE)

    count = len(a("files")[0])
    a("offer", manifest(2 * 1024 * mb, 1), None)
    wait(lambda: a("state")[0] == BATCH_LIMIT)
    a("offer", large[:-1], None)
    wait(lambda: a("state")[0] == UNSUPPORTED)
    assert len(a("files")[0]) == count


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
        test_source_errors()
        test_file_offers()
    finally:
        a.stop()
        b.stop()
    print("File approval, streaming, rollback, activity sequencing, real byte progress, bidirectional text, file and image transport, type consent, identity, limits, echo, reconnect and stale write tests passed.")
