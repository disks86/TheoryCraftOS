#!/usr/bin/env python3
"""Writes tests/data/brotli: streams made by the reference encoder on this computer (libbrotlienc), and index.txt with the size and CRC-32 of what each holds.
The contents are made here, from a fixed seed, so nothing in them is anyone else's."""
import ctypes as C
import pathlib
import random
import zlib

encoder = C.CDLL("libbrotlienc.so.1")
encoder.BrotliEncoderCreateInstance.restype = C.c_void_p
encoder.BrotliEncoderCreateInstance.argtypes = [C.c_void_p] * 3
encoder.BrotliEncoderSetParameter.argtypes = [C.c_void_p, C.c_int, C.c_uint32]
encoder.BrotliEncoderCompressStream.argtypes = [C.c_void_p, C.c_int, C.POINTER(C.c_size_t), C.POINTER(C.c_char_p), C.POINTER(C.c_size_t), C.POINTER(C.c_void_p), C.c_void_p]
encoder.BrotliEncoderTakeOutput.restype = C.c_void_p
encoder.BrotliEncoderTakeOutput.argtypes = [C.c_void_p, C.POINTER(C.c_size_t)]
encoder.BrotliEncoderDestroyInstance.argtypes = [C.c_void_p]
encoder.BrotliEncoderIsFinished.argtypes = [C.c_void_p]
MODE, QUALITY, LGWIN, NPOSTFIX, NDIRECT = 0, 1, 2, 7, 8
PROCESS, FLUSH, FINISH, METADATA = 0, 1, 2, 3


def compress(pieces, **parameters):
    """`pieces`: (operation, bytes) in turn."""
    state = encoder.BrotliEncoderCreateInstance(None, None, None)
    for name, value in parameters.items():
        assert encoder.BrotliEncoderSetParameter(state, globals()[name.upper()], value)
    out = b""
    for operation, data in pieces:
        left, at = C.c_size_t(len(data)), C.c_char_p(data)
        while True:
            none = C.c_size_t(0)
            assert encoder.BrotliEncoderCompressStream(state, operation, C.byref(left), C.byref(at), C.byref(none), None, None)
            size = C.c_size_t(0)
            data_out = encoder.BrotliEncoderTakeOutput(state, C.byref(size))
            if size.value:
                out += C.string_at(data_out, size.value)
            elif left.value == 0 and (operation != FINISH or encoder.BrotliEncoderIsFinished(state)):
                break
    encoder.BrotliEncoderDestroyInstance(state)
    return out


def words(rng, count):
    stock = ("time down life left back code data show only site city open just like free work text year over body love form book play live line help home side more word long "
             "them view find page days full head term each area from true mark able upon high date land news even next case both post used made hand here what name Information "
             "Government International understanding Česká português العربية 中文 https://example.org/ <a href=\"").split(" ")
    return " ".join(rng.choice(stock).capitalize() if rng.random() < 0.1 else rng.choice(stock) for _ in range(count)).encode()


def main():
    rng = random.Random(7932)
    text = words(rng, 4000)
    samples = b"".join(int(8000 * __import__("math").sin(i / 9.0) + rng.randrange(-60, 60)).to_bytes(2, "little", signed=True) for i in range(6000))
    noise = bytes(rng.randrange(256) for _ in range(3000))
    mixed = text[:9000] + samples[:6000] + noise + b"\0" * 70000 + text[3000:12000]
    streams = {
        "empty": compress([(FINISH, b"")], quality=11),
        "one_byte": compress([(FINISH, b"x")], quality=11),
        "one_letter": compress([(FINISH, b"a" * 5000)], quality=11),
        "text_q0": compress([(FINISH, text)], quality=0),
        "text_q4": compress([(FINISH, text)], quality=4),
        "text_q11": compress([(FINISH, text)], quality=11, mode=1),
        "text_window10": compress([(FINISH, text)], quality=9, lgwin=10),
        "samples_font": compress([(FINISH, samples)], quality=11, mode=2),
        "samples_direct": compress([(FINISH, samples)], quality=9, npostfix=2, ndirect=60),
        "noise": compress([(FINISH, noise)], quality=5),
        "mixed_q11": compress([(FINISH, mixed)], quality=11, lgwin=24),
        "mixed_q5": compress([(FINISH, mixed)], quality=5, lgwin=16),
        "pieces": compress([(FLUSH, text[:100]), (METADATA, b"passed over"), (FLUSH, noise), (FINISH, text[:900])], quality=6),
    }
    contents = {"empty": b"", "one_byte": b"x", "one_letter": b"a" * 5000, "noise": noise, "pieces": text[:100] + noise + text[:900]}
    folder = pathlib.Path(__file__).resolve().parent.parent / "tests/data/brotli"
    index = ""
    for name, stream in streams.items():
        kind = name.split("_")[0]
        data = contents.get(name, {"text": text, "samples": samples, "mixed": mixed}.get(kind))
        (folder / (name + ".br")).write_bytes(stream)
        index += "%s %d %08x\n" % (name, len(data), zlib.crc32(data))
    (folder / "index.txt").write_text(index)


main()
