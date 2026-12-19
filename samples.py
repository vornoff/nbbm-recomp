"""Extract the local PCM bank for the viewer."""
import sys
import zipfile
from translate import OUT, output_file

if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    with zipfile.ZipFile(sys.argv[1]) as archive:
        banks = [f for f in archive.infolist()
                 if f.file_size == 524288 and f.CRC == 0x735e6380]
        if len(banks) != 1:
            raise ValueError("Missing or ambiguous PCM bank")
        with output_file("samples", "wb") as stream:
            stream.write(archive.read(banks[0]))
