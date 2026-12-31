"""使用原版纯函数生成同一帧的期望匹配与逐段回复字节，不读取配置或启动设备。"""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "automation"))
sys.path.insert(0, str(Path(__file__).resolve().parent / "compat"))
import auto_reply_core as core
import auto_reply_gate as gate


def vectors():
    for raw in ("01", "ab810203", "fe0000", "a52cff7e", "410042", "616263", "8000fedcba987654"):
        data = bytes.fromhex(raw)
        for pattern in ("??", "?? XX", "?B b:1xxxxxx1", "A? ?C", raw, raw[:2], raw[-2:],
                        "b:1xxxxxxx", "b:1xxxxxx", "GG", "? ?"):
            for mode in range(3):
                rule = dict(match=pattern, mode=mode, reply="{r0} {seq} | {r2-0} {r0^0xff} {seq}")
                yield data, rule, 254

    for algo in range(10):
        for size in (1, 4, 10, 120):
            data = bytes(range(size))
            yield data, dict(match="00", reply="AA {r0-119} FF | {r0+0xff} {r1^5} 55", cs=algo,
                             cs_segs=[dict(start=0, end=-2, algo=3, at=-1),
                                      dict(start=1, end="", algo=algo)]), 0
            payload = data + core.compute_checksum(data, algo)
            rule = dict(match="00", verify=algo, reply="0x55 0x00")
            yield payload, rule, 0
            yield payload[:-1] + bytes([payload[-1] ^ 1]), rule, 0

    for pattern in ("hi", "hello", "中文", "串口", "123"):
        for mode in range(3):
            rule = dict(match=pattern, mode=mode, match_hex=False, reply="你好 {r0}| {seq}", reply_hex=False)
            for text in (pattern, "  " + pattern + "\r\n", pattern + "!", "!" + pattern):
                yield text.encode(), rule, 0

    for reply in ("AA // /*xx\n BB */ CC", "11\v22", "11\f22", "AA /*ab\n*/ 00 //123\n FF",
                  "AA# /* \n 33 */ BB", "0xAA:\t0Xbb,00;ff", "AA #\n BB|CC"):
        yield b"\x00\x00\xff", dict(match="??", reply=reply), 0
    for space in ("\u3000", "\u00a0", "\t", " "):
        yield b"\x00\x00\xff", dict(match=f"??{space}??", reply="AA BB"), 0
    for at in ("0_1", "１", "_1", "1_", "0__1", "+0_1", "-２"):
        yield b"\x00", dict(match="??", reply="11 22 44", cs_segs=[dict(algo=1, at=at)]), 0

    for data in (b"\x00\x00\xff", b"\xfe\x80\x01"):
        for n in (0, 255, 256, 2**32-1, 2**32+1, 2**64+127, 10**120+253):
            for value in (str(n), hex(n)):
                for binary in (False, True):
                    yield data, dict(match="??", reply_hex=binary, cs=3,
                                     reply=f"{{r0+{value}}} {{r1^{value}}}|{{seq}} {{r2+{value}}}"), 255
        for reply in ("{r０+２５７}", "{r0^００１}", "{r0+0XFF}", "{r0+}", "{r0-8}",
                      "{r0002-0}", "{r4294967297}", "{r2^0x}", "{r99} || {seq} | {seq}"):
            yield data, dict(match="??", reply=f"AA {reply} 55|33"), 254
        for value in (-4294967295, -5, -1, 0, 1, 3, 10, 4294967296, 4294967297, "4294967297",
                      "9"*60, "bad", None, "", 1.9):
            for key in ("start", "end", "at", "algo"):
                seg = dict(algo=1, start=0, end=-1)
                seg[key] = value
                yield data, dict(match="??", reply="11 22 44", cs_segs=[seg, dict(algo=3)]), 0
            for key in ("cs", "verify", "min_len", "max_len"):
                yield data, dict(match="??", reply="11 22 44", **{key: value}), 0


def compare(data, rule, seq):
    hit = core.hit_test(rule, data, data.decode("utf8", "replace"))
    minimum, maximum = (core.to_int(rule.get(k)) for k in ("min_len", "max_len"))
    hit = hit and gate.len_filter_ok(len(data), minimum, maximum)
    verified = hit and core.frame_ok(data, core.to_int(rule.get("verify")))
    parts = []
    if verified:
        outputs, _ = core.build_parts(rule, data, seq=seq)
        for part in outputs:
            frame = core.compose_frame(part, rule.get("reply_hex", True), rule.get("cs_segs"),
                                       rule.get("cs", 0), lambda text: text.encode())
            parts.append((frame or b"").hex())
    return dict(data=data.hex(), rule=rule, seq=seq, hit=hit, verified=verified, parts=parts)


if __name__ == "__main__":
    print(json.dumps([compare(*row) for row in vectors()]))
