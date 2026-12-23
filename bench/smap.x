# sourcemap 专项基准：映射收集 / VLQ 编码 / 解码往返
import sourcemap

def work(n):
    acc = 0
    i = 0
    while i < n:
        s = sourcemap.SourceMap(file="out.js", source="a.js")
        j = 0
        while j < 30:
            s.add_mapping(j + 1, j * 3 + 1, j + 1, j * 2 + 1, "a.js", "fn" + str(j))
            j += 1
        enc = s.encode()
        segs = sourcemap.decode_mappings(enc, s.sources(), s.names())
        acc += len(enc) + len(segs)
        i += 1
    j = 0
    while j < 20000:
        acc += sourcemap.vlq_decode(sourcemap.vlq_encode(j * 7 - 50))
        j += 1
    return acc
print(work(3000))
