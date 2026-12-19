# Build a 32-bit libusb-1.0.dll proxy that publishes DcTester readings
# to agent-reading.json while the original program keeps running.
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

APP = Path(__file__).resolve().parent.parent
BRIDGE = Path(__file__).resolve().parent
TCC = Path(r"C:\Users\admin\AppData\Local\Temp\tcc-win32\tcc\tcc.exe")
TCC_INC = Path(r"C:\Users\admin\AppData\Local\Temp\tcc-win32\tcc\include")
TCC_LIB = Path(r"C:\Users\admin\AppData\Local\Temp\tcc-win32\tcc\lib")
HOOKS = {
    "libusb_interrupt_transfer",
    "libusb_bulk_transfer",
    "libusb_control_transfer",
    "libusb_submit_transfer",
}
EXPECT_RET = {
    "libusb_interrupt_transfer": 24,
    "libusb_bulk_transfer": 24,
    "libusb_control_transfer": 32,
    "libusb_submit_transfer": 4,
}


def parse_exports(path: Path):
    data = path.read_bytes()
    e = struct.unpack_from("<I", data, 0x3C)[0]
    opt = e + 24
    optsize = struct.unpack_from("<H", data, e + 20)[0]
    nsec = struct.unpack_from("<H", data, e + 6)[0]
    exp_rva, exp_sz = struct.unpack_from("<II", data, opt + 96)
    sec_off = opt + optsize
    sections = []
    for i in range(nsec):
        name, vsz, va, rsz, raw = struct.unpack_from("<8sIIII", data, sec_off + i * 40)
        sections.append((va, max(vsz, rsz), raw))

    def r2o(rva):
        for va, sz, raw in sections:
            if va <= rva < va + sz:
                return raw + (rva - va)
        raise RuntimeError(hex(rva))

    o = r2o(exp_rva)
    _, _, _, _, _, base, nfunc, nnames, afunc, anames, aords = struct.unpack_from(
        "<IIHHIIIIIII", data, o
    )
    names_o, ords_o = r2o(anames), r2o(aords)
    seen = []
    have = set()
    for i in range(nnames):
        nrva = struct.unpack_from("<I", data, names_o + i * 4)[0]
        no = r2o(nrva)
        nm = data[no : data.index(b"\x00", no)].decode()
        if nm not in have:
            have.add(nm)
            seen.append(nm)
    return seen


def vendor_dll() -> Path:
    cur = APP / "libusb-1.0.dll"
    orig = APP / "libusb-1.0.original.dll"
    blob = cur.read_bytes()
    if b"libusb-1.0.24" in blob:
        if not orig.exists():
            shutil.copy2(cur, orig)
        return cur
    if orig.exists() and b"libusb-1.0.24" in orig.read_bytes():
        return orig
    raise SystemExit("找不到原始 libusb-1.0.dll，已停止，避免覆盖错文件。")


def generate(names):
    """Fill bridge.c placeholders and write build/proxy.c."""
    template = (BRIDGE / "bridge.c").read_text(encoding="ascii")
    tramps = []
    binds = []
    for name in names:
        if name not in HOOKS:
            tramps.append("TRAMP(%s)\n" % name)
        binds.append('    real_%s = (void *)GetProcAddress(mod, "%s");\n' % (name, name))
    source = template.replace("__TRAMPS__\n", "".join(tramps), 1)
    source = source.replace("__BINDS__", "".join(binds), 1)
    if "__TRAMPS__" in source or "__BINDS__" in source:
        raise SystemExit("bridge.c placeholders were not fully replaced")
    out_dir = BRIDGE / "build"
    out_dir.mkdir(exist_ok=True)
    out = out_dir / "proxy.c"
    out.write_text(source, encoding="ascii", newline="\n")
    return out



def compile_proxy() -> Path:
    out = BRIDGE / "build" / "proxy.dll"
    cmd = [
        str(TCC),
        "-I", str(TCC_INC),
        "-I", str(TCC_INC / "winapi"),
        "-L", str(TCC_LIB),
        "-shared",
        str(BRIDGE / "build" / "proxy.c"),
        "-o", str(out),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(r.stdout + r.stderr)
        raise SystemExit("编译代理 DLL 失败")
    return out


def patch_dll(path: Path):
    data = bytearray(path.read_bytes())
    e = struct.unpack_from("<I", data, 0x3C)[0]
    opt = e + 24
    optsize = struct.unpack_from("<H", data, e + 20)[0]
    nsec = struct.unpack_from("<H", data, e + 6)[0]
    exp_rva, exp_sz = struct.unpack_from("<II", data, opt + 96)
    sec_off = opt + optsize
    sections = []
    for i in range(nsec):
        name, vsz, va, rsz, raw = struct.unpack_from("<8sIIII", data, sec_off + i * 40)
        sections.append((va, max(vsz, rsz), raw))

    def r2o(rva):
        for va, sz, raw in sections:
            if va <= rva < va + sz:
                return raw + (rva - va)
        raise RuntimeError(hex(rva))

    o = r2o(exp_rva)
    _, _, _, _, _, base, nfunc, nnames, afunc, anames, aords = struct.unpack_from(
        "<IIHHIIIIIII", data, o
    )
    names_o, ords_o, funcs_o = r2o(anames), r2o(aords), r2o(afunc)
    dllmain_rva = None
    patched = 0
    renamed = 0
    entries = []
    for i in range(nnames):
        nrva = struct.unpack_from("<I", data, names_o + i * 4)[0]
        ord_ = struct.unpack_from("<H", data, ords_o + i * 2)[0]
        no = r2o(nrva)
        end = data.index(b"\x00", no)
        nm = data[no:end].decode()
        frva = struct.unpack_from("<I", data, funcs_o + ord_ * 4)[0]
        fo = r2o(frva)
        if nm == "_DllMain@12":
            dllmain_rva = frva
        if nm.startswith("_libusb_") and "@" in nm:
            plain, _, stack = nm[1:].partition("@")
            stack_n = int(stack)
            if plain in EXPECT_RET and EXPECT_RET[plain] != stack_n:
                raise SystemExit(f"{nm} 的 stdcall 栈大小不是预期的 {EXPECT_RET[plain]}")
            new = plain.encode()
            if len(new) >= (end - no):
                raise SystemExit(f"导出名太长，无法改成 {plain}")
            data[no : no + len(new)] = new
            data[no + len(new)] = 0
            renamed += 1
            entries.append((plain, nrva, ord_))
            continue
        blob = bytes(data[fo : fo + 32])
        # Skip the frame setup and land on `call ensure_init`, which is
        # followed by `jmp dword ptr [real_fn]`.
        if blob[:10] == bytes.fromhex("5589e581ec0000000090") and blob[10] == 0xE8 and blob.find(b"\xff\x25") > 10:
            data[fo : fo + 5] = b"\xe9" + struct.pack("<i", 5)
            patched += 1
        entries.append((nm, nrva, ord_))
    # Renaming stdcall exports changes alphabetical order. The loader
    # binary-searches this table, so an unsorted table looks like a missing entry.
    entries.sort(key=lambda item: item[0])
    for i, (nm, nrva, ord_) in enumerate(entries):
        struct.pack_into("<I", data, names_o + i * 4, nrva)
        struct.pack_into("<H", data, ords_o + i * 2, ord_)
    for i in range(1, len(entries)):
        if entries[i][0] <= entries[i - 1][0]:
            raise SystemExit(f"导出名没有严格排序: {entries[i][0]}")
    if dllmain_rva is None:
        raise SystemExit("没有找到 DllMain")
    struct.pack_into("<I", data, opt + 16, dllmain_rva)
    if renamed != 4:
        raise SystemExit(f"stdcall 导出名改了 {renamed} 个，预期 4 个")
    if patched < 80:
        raise SystemExit(f"只修补了 {patched} 个跳转，预期 80 个以上")
    path.write_bytes(data)
    print(f"patched jumps={patched} renamed={renamed} entry={dllmain_rva:#x}")


def test_load(proxy: Path, vendor: Path):
    td = Path(r"C:\Users\admin\AppData\Local\Temp\b50-bridge-test")
    if td.exists():
        shutil.rmtree(td, ignore_errors=True)
    td.mkdir(parents=True)
    shutil.copy2(proxy, td / "libusb-1.0.dll")
    shutil.copy2(vendor, td / "libusb_orig.dll")
    for dep in ("vcruntime140d.dll", "ucrtbased.dll"):
        shutil.copy2(APP / dep, td / dep)
    exe_c = td / "load.c"
    exe_c.write_text(
        "#include <windows.h>\n"
        "#include <stdio.h>\n"
        "int main(void) {\n"
        "  HMODULE m = LoadLibraryA(\"libusb-1.0.dll\");\n"
        "  void *a; void *b; void *c;\n"
        "  printf(\"load %p err %lu\\n\", m, GetLastError());\n"
        "  if (!m) return 1;\n"
        "  a = (void *)GetProcAddress(m, \"libusb_alloc_transfer\");\n"
        "  b = (void *)GetProcAddress(m, \"libusb_init\");\n"
        "  c = (void *)GetProcAddress(m, \"libusb_interrupt_transfer\");\n"
        "  printf(\"alloc %p init %p interrupt %p\\n\", a, b, c);\n"
        "  return (a && b && c) ? 0 : 1;\n"
        "}\n",
        encoding="ascii",
    )
    exe = td / "load.exe"
    r = subprocess.run(
        [str(TCC), "-I", str(TCC_INC), "-I", str(TCC_INC / "winapi"), "-L", str(TCC_LIB),
         str(exe_c), "-o", str(exe)],
        capture_output=True, text=True,
    )
    if r.returncode != 0:
        sys.stderr.write(r.stdout + r.stderr)
        raise SystemExit("测试程序编译失败")
    run = subprocess.run([str(exe)], cwd=str(td), capture_output=True, text=True)
    print(run.stdout.strip(), run.stderr.strip())
    if run.returncode != 0:
        raise SystemExit("代理 DLL 无法加载")
    js = td / "agent-reading.json"
    if not js.exists():
        raise SystemExit("DllMain 没有写出 agent-reading.json")
    text = js.read_text(encoding="utf-8")
    print("test json:", text.strip())
    if "waiting" not in text and "error-load-libusb" not in text:
        raise SystemExit("测试 JSON 内容不对")
    if "error-load-libusb" in text:
        raise SystemExit("代理没有加载到 libusb_orig.dll")


def stop_app():
    subprocess.run(["taskkill", "/IM", "DcTester.exe", "/F"], capture_output=True)
    for _ in range(20):
        listed = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq DcTester.exe"],
            capture_output=True, text=True,
        )
        if "DcTester.exe" not in listed.stdout:
            return
        time.sleep(0.25)
    raise SystemExit("DcTester.exe 仍在运行，无法替换 DLL")


def install(proxy: Path, vendor: Path):
    stop_app()
    real = APP / "libusb_orig.dll"
    orig = APP / "libusb-1.0.original.dll"
    if not orig.exists():
        shutil.copy2(vendor, orig)
    shutil.copy2(vendor, real)
    target = APP / "libusb-1.0.dll"
    last_error = None
    for _ in range(8):
        try:
            shutil.copy2(proxy, target)
            last_error = None
            break
        except PermissionError as exc:
            last_error = exc
            time.sleep(0.25)
    if last_error:
        raise last_error
    print("installed", target, "size", target.stat().st_size)


def main():
    vendor = vendor_dll()
    names = parse_exports(vendor)
    missing = HOOKS - set(names)
    if missing:
        raise SystemExit(f"原始 DLL 缺少导出: {missing}")
    print(f"exports {len(names)}")
    generate(names)
    proxy = compile_proxy()
    patch_dll(proxy)
    test_load(proxy, vendor)
    install(proxy, vendor)
    print("BUILD_OK")


if __name__ == "__main__":
    main()
