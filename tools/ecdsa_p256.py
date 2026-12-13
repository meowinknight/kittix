"""ECDSA over NIST P-256 with SHA-256 (FIPS 186-4), deterministic nonces (RFC 6979).

Signs the Kittix repository index (build.py --repo); Kittix checks it with BearSSL's
br_ecdsa_i31_vrfy_raw. Signatures are raw r || s, 32 bytes each. Plain Python, no packages.
Run this file to self-test it.
"""
import hashlib, hmac

p = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
a = p - 3
b = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
n = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
G = (0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296,
     0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5)


def _add(P, Q):
    if P is None: return Q
    if Q is None: return P
    if P[0] == Q[0] and (P[1] + Q[1]) % p == 0: return None
    if P == Q: l = (3 * P[0] * P[0] + a) * pow(2 * P[1], -1, p) % p
    else: l = (Q[1] - P[1]) * pow(Q[0] - P[0], -1, p) % p
    x = (l * l - P[0] - Q[0]) % p
    return (x, (l * (P[0] - x) - P[1]) % p)


def _mul(k, P):
    R = None
    while k:
        if k & 1: R = _add(R, P)
        P = _add(P, P)
        k >>= 1
    return R


def public_key(d):
    """uncompressed point: 04 || X || Y (65 bytes)"""
    X, Y = _mul(d, G)
    return b"\x04" + X.to_bytes(32, "big") + Y.to_bytes(32, "big")


def _nonce(d, h):                                     # RFC 6979 section 3.2
    x, h1 = d.to_bytes(32, "big"), (int.from_bytes(h, "big") % n).to_bytes(32, "big")
    V, K = b"\x01" * 32, b"\x00" * 32
    K = hmac.new(K, V + b"\x00" + x + h1, hashlib.sha256).digest(); V = hmac.new(K, V, hashlib.sha256).digest()
    K = hmac.new(K, V + b"\x01" + x + h1, hashlib.sha256).digest(); V = hmac.new(K, V, hashlib.sha256).digest()
    while True:
        V = hmac.new(K, V, hashlib.sha256).digest()
        k = int.from_bytes(V, "big")
        if 1 <= k < n: return k
        K = hmac.new(K, V + b"\x00", hashlib.sha256).digest(); V = hmac.new(K, V, hashlib.sha256).digest()


def sign(d, msg):
    h = hashlib.sha256(msg).digest()
    e, k = int.from_bytes(h, "big"), _nonce(d, h)
    r = _mul(k, G)[0] % n
    s = pow(k, -1, n) * (e + r * d) % n
    assert r and s
    return r.to_bytes(32, "big") + s.to_bytes(32, "big")


def verify(pub, msg, sig):
    Q = (int.from_bytes(pub[1:33], "big"), int.from_bytes(pub[33:65], "big"))
    r, s = int.from_bytes(sig[:32], "big"), int.from_bytes(sig[32:], "big")
    if not (0 < r < n and 0 < s < n): return False
    e, w = int.from_bytes(hashlib.sha256(msg).digest(), "big"), pow(s, -1, n)
    R = _add(_mul(e * w % n, G), _mul(r * w % n, Q))
    return R is not None and R[0] % n == r


if __name__ == "__main__":
    # RFC 6979 A.2.5 test vector: P-256, SHA-256, message "sample"
    d = 0xC9AFA9D845BA75166B5C215767B1D6934E50C3DB36E89B127B8A622B120F6721
    sig = sign(d, b"sample")
    assert sig.hex() == ("efd48b2aacb6a8fd1140dd9cd45e81d69d2c877b56aaf991c34d0ea84eaf3716"
                         "f7cb1c942d657c41d436c7a1b6e29f65f3e900dbb9aff4064dc4ab2f843acda8"), sig.hex()
    assert verify(public_key(d), b"sample", sig) and not verify(public_key(d), b"samplf", sig)
    print("ecdsa_p256: ok")
