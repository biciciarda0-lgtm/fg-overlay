"""Read-only static audit of the two hash-pinned dependency source trees."""
from pathlib import Path
import hashlib
import re
import sys

base = Path(sys.argv[1])
deps = {"Vulkan-Headers": base / "vkh-src", "ZeroFG": base / "zerofg-src"}
danger = re.compile(r'\b(?:WinHttp\w*|InternetOpen\w*|URLDownloadToFile\w*|WSAStartup|CreateRemoteThread|WriteProcessMemory|VirtualAllocEx|CryptUnprotectData|CredRead\w*|SetWindowsHookEx\w*|GetAsyncKeyState)\b')
dynamic = re.compile(r'\b(?:LoadLibrary(?:Ex)?[AW]?|GetProcAddress|dlopen|dlsym)\b')
build = re.compile(r'\b(?:FetchContent_Declare|ExternalProject_Add|execute_process|file\s*\(\s*DOWNLOAD|curl|wget)\b')
source_ext = {".c", ".cc", ".cpp", ".h", ".hpp", ".hxx", ".inl", ".inc", ".comp", ".hlsl", ".glsl", ".vert", ".frag"}
for label, root in deps.items():
    if not root.is_dir():
        raise SystemExit(f"missing extracted {label} source")
    files = [p for p in root.rglob("*") if p.is_file() and ".git" not in p.relative_to(root).parts]
    count = hits = 0
    print(f"{label}: {len(files)} files in extracted pinned source tree")
    for p in sorted(files):
        rel = p.relative_to(root).as_posix()
        if p.suffix.lower() == ".spv":
            data = p.read_bytes()
            if len(data) < 20 or len(data) % 4 or data[:4] != b"\x03\x02\x23\x07":
                raise SystemExit(f"invalid SPIR-V container: {label}/{rel}")
            print(f"SPIR-V {label}/{rel} sha256={hashlib.sha256(data).hexdigest()}")
        if p.suffix.lower() not in source_ext and p.name != "CMakeLists.txt" and p.suffix.lower() != ".cmake":
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        count += 1
        for i, line in enumerate(text.splitlines(), 1):
            m = danger.search(line)
            if m:
                hits += 1
                print(f"REVIEW API {label}/{rel}:{i} {m.group()}")
            m = dynamic.search(line)
            if m and label == "ZeroFG":
                print(f"Dynamic loader review {label}/{rel}:{i} {m.group()}")
            m = build.search(line)
            if m and (p.name == "CMakeLists.txt" or p.suffix.lower() == ".cmake"):
                print(f"Build action {label}/{rel}:{i} {m.group()}")
    print(f"{label}: inspected {count} source/build files; {hits} sensitive API markers")
print("Static marker audit completed; not a vulnerability-free or malware-free guarantee.")
