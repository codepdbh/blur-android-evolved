import sys, hashlib, pefile, collections
p = sys.argv[1]
data = open(p,'rb').read()
pe = pefile.PE(p)
print("SHA256", hashlib.sha256(data).hexdigest()); print("size", len(data))
print("machine", hex(pe.FILE_HEADER.Machine), "timestamp", pe.FILE_HEADER.TimeDateStamp, "chars", hex(pe.FILE_HEADER.Characteristics))
oh = pe.OPTIONAL_HEADER
print("imagebase", hex(oh.ImageBase), "entry", hex(oh.AddressOfEntryPoint), "subsystem", oh.Subsystem, "dllchars", hex(oh.DllCharacteristics), "linker", oh.MajorLinkerVersion, oh.MinorLinkerVersion, "sizeofimage", hex(oh.SizeOfImage))
for s in pe.sections:
    print("SECTION", s.Name.rstrip(b'\0').decode(errors='replace'), hex(s.VirtualAddress), hex(s.Misc_VirtualSize), hex(s.SizeOfRawData), hex(s.Characteristics), "entropy %.2f"%s.get_entropy())
for dd in oh.DATA_DIRECTORY:
    if dd.Size: print("DIR", dd.name, hex(dd.VirtualAddress), hex(dd.Size))
if hasattr(pe,'DIRECTORY_ENTRY_IMPORT'):
    for e in pe.DIRECTORY_ENTRY_IMPORT:
        names=[(i.name.decode() if i.name else f"ord{i.ordinal}") for i in e.imports]
        print("IMPORT", e.dll.decode(), len(names), ",".join(names))
if hasattr(pe,'DIRECTORY_ENTRY_DELAY_IMPORT'):
    for e in pe.DIRECTORY_ENTRY_DELAY_IMPORT:
        print("DELAYIMPORT", e.dll.decode(), ",".join((i.name.decode() if i.name else str(i.ordinal)) for i in e.imports))
if hasattr(pe,'DIRECTORY_ENTRY_EXPORT'):
    for s in pe.DIRECTORY_ENTRY_EXPORT.symbols: print("EXPORT", s.name, hex(s.address))
if hasattr(pe,'DIRECTORY_ENTRY_TLS'):
    t=pe.DIRECTORY_ENTRY_TLS.struct; print("TLS", t)
if hasattr(pe,'DIRECTORY_ENTRY_BASERELOC'):
    print("RELOC blocks", len(pe.DIRECTORY_ENTRY_BASERELOC), "entries", sum(len(b.entries) for b in pe.DIRECTORY_ENTRY_BASERELOC))
if hasattr(pe,'VS_VERSIONINFO') and hasattr(pe,'FileInfo'):
    for fi in pe.FileInfo:
        for f in fi:
            if hasattr(f,'StringTable'):
                for st in f.StringTable:
                    for k,v in st.entries.items(): print("VER", k.decode(), v.decode())
