sizes = [
    "100M",
    "100M"
]

pref = "/tmp/"
files = [
    pref + "one.gguf",
    pref + "two.gguf"
]

def _generate_remap():
    """
    Use this to regenerate the mapping in case you want to change the default
    """
    import random
    import string

    chars = string.printable
    shuffled = list(chars)
    random.shuffle(shuffled)
    return {k: v for k, v in zip(chars, shuffled)}

remap = {'0': 'L', '1': '.', '2': 'k', '3': '|', '4': '&', '5': 'v', '6': '?', '7': ')', '8': 'G', '9': 'o', 'a': 's', 'b': 'V', 'c': 'u', 'd': '!', 'e': '\t', 'f': 'S', 'g': '"', 'h': 'P', 'i': 'n', 'j': 'N', 'k': '0', 'l': 'B', 'm': '#', 'n': '_', 'o': '4', 'p': '=', 'q': '\r', 'r': 'Q', 's': 'h', 't': '%', 'u': 'R', 'v': '[', 'w': '^', 'x': 'Z', 'y': 'y', 'z': 'l', 'A': '+', 'B': 'g', 'C': 'b', 'D': 't', 'E': ':', 'F': '\\', 'G': '@', 'H': '$', 'I': 'z', 'J': '1', 'K': '}', 'L': '7', 'M': 'Y', 'N': "'", 'O': 'I', 'P': '\n', 'Q': 'x', 'R': 'E', 'S': ']', 'T': 'q', 'U': '`', 'V': 'U', 'W': '8', 'X': '{', 'Y': 'M', 'Z': '*', '!': '~', '"': 'F', '#': 'e', '$': ' ', '%': 'T', '&': 'O', "'": '(', '(': 'w', ')': 'W', '*': 'a', '+': 'X', ',': '\x0b', '-': 'f', '.': '2', '/': 'm', ':': 'C', ';': '<', '<': 'p', '=': '6', '>': 'D', '?': '9', '@': 'r', '[': ';', '\\': '-', ']': '>', '^': 'K', '_': 'H', '`': 'i', '{': 'c', '|': '\x0c', '}': 'J', '~': ',', ' ': 'A', '\t': 'd', '\n': '3', '\r': 'j', '\x0b': '/', '\x0c': '5'}

sock = "/tmp/fastfetch_plugin.sock"


def _scramble(s):
    return "".join(remap.get(c, c) for c in s)


def _build_inv_table():
    inv = [0] * 256
    for orig, scr in remap.items():
        inv[ord(scr)] = ord(orig)
    return inv


_inv = _build_inv_table()


def _bytes_str(s):
    return ", ".join(f"0x{ord(c):02x}" for c in s)


with open("scrambled.h", "w") as out_c:
    out_c.write("#ifndef SCRAMBLED_H\n")
    out_c.write("#define SCRAMBLED_H\n\n")
    out_c.write("#include <stddef.h>\n")
    out_c.write("#include <stdint.h>\n\n")

    out_c.write("static const uint8_t descramble_table[256] = {\n")
    for i in range(0, 256, 16):
        vals = ", ".join(f"0x{_inv[j]:02x}" for j in range(i, i + 16))
        out_c.write(f"    {vals},\n")
    out_c.write("};\n\n")

    def write_array(name, strings):
        maxlen = max(len(s) for s in strings)
        out_c.write(
            f"static const struct {{ uint8_t len; uint8_t data[{maxlen}]; }} {name}[] = {{\n"
        )
        for s in strings:
            scr = _scramble(s)
            out_c.write(f"    {{ {len(scr)}, {{ {_bytes_str(scr)} }} }},\n")
        out_c.write("};\n\n")

    write_array("scrambled_sizes", sizes)
    write_array("scrambled_files", files)

    scr_sock = _scramble(sock)
    out_c.write(
        f"static const struct {{ uint8_t len; uint8_t data[{len(scr_sock)}]; }} "
        f"scrambled_sock = {{ {len(scr_sock)}, {{ {_bytes_str(scr_sock)} }} }};\n\n"
    )

    out_c.write("static void descramble(const uint8_t *in, char *out, size_t len) {\n")
    out_c.write("    for (size_t i = 0; i < len; i++)\n")
    out_c.write("        out[i] = (char)descramble_table[in[i]];\n")
    out_c.write("    out[len] = '\\0';\n")
    out_c.write("}\n\n")

    out_c.write("#endif /* SCRAMBLED_H */\n")
