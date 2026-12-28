# SPDX-License-Identifier: GPL-2.0
# luks_encrypt.py image content offset mode sector key
# Encrypts the content of a LUKS image with OpenSSL, as dm-crypt does.
import sys, hashlib
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms as a, modes as m
image, content, offset, mode, size, key = sys.argv[1:]
offset, size, key = int(offset), int(size), open(key, 'rb').read(); data = open(content, 'rb').read()
def one(alg, how, block): e = Cipher(alg, how).encryptor(); return e.update(block) + e.finalize()
with open(image, 'r+b') as f:
    f.seek(offset)
    for at in range(0, len(data), size):
        n = at // 512; n = n & 0xffffffff if mode.endswith('plain') else n; iv = n.to_bytes(16, 'little'); block = data[at:at + size]
        if 'xts' in mode: f.write(one(a.AES(key), m.XTS(iv), block))
        else:
            if 'essiv' in mode: iv = one(a.AES(hashlib.sha256(key).digest()), m.ECB(), iv)
            f.write(one(a.AES(key), m.CBC(iv), block))
