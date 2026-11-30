import sys, pefile
from capstone import *
pe = pefile.PE(sys.argv[1], fast_load=True)
va = int(sys.argv[2],16); n=int(sys.argv[3]) if len(sys.argv)>3 else 40
rva = va - pe.OPTIONAL_HEADER.ImageBase
data = pe.get_data(rva, n*8)
md = Cs(CS_ARCH_X86, CS_MODE_32)
for i,ins in enumerate(md.disasm(data, va)):
    if i>=n: break
    print(f"{ins.address:08x}: {ins.bytes.hex():20s} {ins.mnemonic} {ins.op_str}")
