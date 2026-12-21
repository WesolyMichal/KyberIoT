import argparse
import os
import socket
import struct
import time
import zlib
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, padding
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from kyber_py.ml_kem import ML_KEM_512

HOST = "0.0.0.0"
PORT = 5000

MSG_PK = 0x01
MSG_CT = 0x02
MSG_AES_MSG = 0x03
MSG_IMAGE_PAGE = 0x04
MSG_PK_SIG = 0x05

OLED_W = 128
OLED_H = 64
OLED_PAGES = OLED_H // 8


def recv_exact(conn: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = conn.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("Client disconnected")
        buf.extend(chunk)
    return bytes(buf)


def recv_frame(conn: socket.socket) -> tuple[int, bytes]:
    hdr = recv_exact(conn, 3)
    msg_type, length = struct.unpack("<BH", hdr)
    payload = recv_exact(conn, length) if length > 0 else b""
    return msg_type, payload


def send_frame(conn: socket.socket, msg_type: int, payload: bytes) -> None:
    hdr = struct.pack("<BH", msg_type, len(payload))
    conn.sendall(hdr + payload)


def aes128_cbc_encrypt_raw(key16: bytes, plaintext_16n: bytes) -> bytes:
    """Encrypt a multiple-of-16 buffer with a fresh random IV (returns IV + CT)."""
    if len(plaintext_16n) % 16 != 0:
        raise ValueError("Plaintext length must be a multiple of 16")
    iv = os.urandom(16)
    cipher = Cipher(algorithms.AES(key16), modes.CBC(iv))
    enc = cipher.encryptor()
    ct = enc.update(plaintext_16n) + enc.finalize()
    return iv + ct


def aes128_cbc_encrypt(key16: bytes, plaintext: bytes) -> bytes:
    padder = padding.PKCS7(128).padder()
    padded = padder.update(plaintext) + padder.finalize()
    return aes128_cbc_encrypt_raw(key16, padded)


def aes128_cbc_decrypt(key16: bytes, payload: bytes) -> bytes:
    if len(payload) < 32 or (len(payload) - 16) % 16 != 0:
        raise ValueError(f"Invalid AES-CBC payload length: {len(payload)}")
    iv, ct = payload[:16], payload[16:]
    cipher = Cipher(algorithms.AES(key16), modes.CBC(iv))
    dec = cipher.decryptor()
    padded = dec.update(ct) + dec.finalize()
    unpadder = padding.PKCS7(128).unpadder()
    return unpadder.update(padded) + unpadder.finalize()


def make_demo_framebuffer() -> bytes:
    """Generate a built-in 128x64 SH1106 page-major demo image (no Pillow needed)."""
    fb = bytearray(OLED_W * OLED_PAGES)

    def set_px(x: int, y: int) -> None:
        if 0 <= x < OLED_W and 0 <= y < OLED_H:
            fb[(y // 8) * OLED_W + x] |= 1 << (y % 8)

    # Double border
    for x in range(OLED_W):
        set_px(x, 0)
        set_px(x, OLED_H - 1)
    for y in range(OLED_H):
        set_px(0, y)
        set_px(OLED_W - 1, y)

    # Padlock icon centered
    for x in range(48, 80):
        for y in range(30, 52):
            if x in (48, 49, 78, 79) or y in (30, 31, 50, 51):
                set_px(x, y)
            elif (x - 64) ** 2 + (y - 40) ** 2 <= 9:
                set_px(x, y)
            elif 62 <= x <= 65 and 40 <= y <= 46:
                set_px(x, y)

    # Shackle arc
    for x in range(52, 76):
        for y in range(12, 30):
            dx = x - 64
            dy = y - 22
            d2 = dx * dx + dy * dy
            if (y <= 22 and 81 <= d2 <= 144) or (y > 22 and abs(dx) in (10, 11)):
                set_px(x, y)

    # Decorative corner diamonds
    for cx, cy in ((18, 32), (110, 32)):
        for d in range(-10, 11):
            for t in (-1, 0, 1):
                set_px(cx + d, cy + (10 - abs(d)) + t)
                set_px(cx + d, cy - (10 - abs(d)) + t)

    return bytes(fb)


def load_image_to_sh1106(path: str, invert: bool = False, dither: bool = True) -> bytes:
    """Convert any image file (PNG/JPG/BMP) into 1024-byte SH1106 page-major format."""
    from PIL import Image, ImageOps

    img = Image.open(path).convert("L")
    img = img.resize((OLED_W, OLED_H), Image.Resampling.LANCZOS)
    if invert:
        img = ImageOps.invert(img)
    if dither:
        mono = img.convert("1", dither=Image.Dither.FLOYDSTEINBERG)
    else:
        mono = img.point(lambda p: 255 if p >= 128 else 0, mode="1")

    px = mono.load()
    fb = bytearray(OLED_W * OLED_PAGES)
    for page in range(OLED_PAGES):
        for x in range(OLED_W):
            byte = 0
            for bit in range(8):
                y = page * 8 + bit
                if px[x, y] > 0:
                    byte |= 1 << bit
            fb[page * OLED_W + x] = byte
    return bytes(fb)


def send_encrypted_image(conn: socket.socket, aes_key: bytes, fb: bytes) -> None:
    if len(fb) != OLED_W * OLED_PAGES:
        raise ValueError(f"Framebuffer must be {OLED_W * OLED_PAGES} bytes, got {len(fb)}")

    for page in range(OLED_PAGES):
        chunk = fb[page * OLED_W : (page + 1) * OLED_W]
        enc = aes128_cbc_encrypt_raw(aes_key, chunk)  # 16B IV + 128B CT
        payload = bytes([page]) + enc
        send_frame(conn, MSG_IMAGE_PAGE, payload)
        print(f"[IMG TX] page {page}/7 ({len(payload)}B)")
        time.sleep(0.08)


def verify_ecdsa_p256(pubkey64: bytes, sig64: bytes, message: bytes) -> None:
    """Verify ATECC608A raw 64-byte P-256 public key (X||Y) and raw signature (r||s)."""
    x = int.from_bytes(pubkey64[:32], "big")
    y = int.from_bytes(pubkey64[32:], "big")
    r = int.from_bytes(sig64[:32], "big")
    s = int.from_bytes(sig64[32:], "big")

    pub = ec.EllipticCurvePublicNumbers(x, y, ec.SECP256R1()).public_key()
    der_sig = encode_dss_signature(r, s)
    pub.verify(der_sig, message, ec.ECDSA(hashes.SHA256()))


def handle_client(conn: socket.socket, addr, image_fb: bytes, pinned_pubkey: bytes | None) -> None:
    print(f"[+] Connected by {addr[0]}:{addr[1]}")

    # 1. Receive ML-KEM-512 public key (ek = 800 bytes) from PIC-IoT
    msg_type, ek = recv_frame(conn)
    if msg_type != MSG_PK or len(ek) != 800:
        raise ValueError(f"Expected MSG_PK (800B), got type={msg_type} len={len(ek)}")
    print(f"[KEM] Received ek ({len(ek)}B): {ek[:8].hex()}... crc32={zlib.crc32(ek):#010x}")

    # 1b. Receive ATECC608A P-256 public key (64B) + ECDSA signature over SHA-256(ek) (64B)
    msg_type, pk_sig = recv_frame(conn)
    if msg_type != MSG_PK_SIG or len(pk_sig) != 128:
        raise ValueError(f"Expected MSG_PK_SIG (128B), got type={msg_type} len={len(pk_sig)}")
    dev_pubkey, dev_sig = pk_sig[:64], pk_sig[64:]
    print(f"[SIG] Device pubkey: {dev_pubkey.hex()}")

    if pinned_pubkey is not None and dev_pubkey != pinned_pubkey:
        raise ValueError("Device public key does not match --pin-pubkey!")

    try:
        verify_ecdsa_p256(dev_pubkey, dev_sig, ek)
    except InvalidSignature as exc:
        raise ValueError("ECDSA signature verification FAILED!") from exc
    print("[SIG] ECDSA P-256 signature VALID (ek authenticated by ATECC608A)")

    # 2. Encapsulate shared secret & send ciphertext (ct = 768 bytes)
    ss, ct = ML_KEM_512.encaps(ek)
    aes_key = ss[:16]
    print(f"[KEM] Shared secret: {ss.hex()}")
    print(f"[KEM] AES-128 key:   {aes_key.hex()}")
    send_frame(conn, MSG_CT, ct)
    print(f"[KEM] Sent ct ({len(ct)}B)")

    # 3. Receive encrypted hello message from PIC-IoT
    msg_type, payload = recv_frame(conn)
    if msg_type != MSG_AES_MSG:
        raise ValueError(f"Expected MSG_AES_MSG, got type={msg_type}")
    plaintext = aes128_cbc_decrypt(aes_key, payload)
    print(f"[AES RX] {plaintext.decode('utf-8', errors='replace')}")

    # 4. Send encrypted 128x64 OLED bitmap page-by-page (8 x 128B)
    send_encrypted_image(conn, aes_key, image_fb)
    print("[IMG TX] Done!")


def main() -> None:
    parser = argparse.ArgumentParser(description="ML-KEM-512 + AES-128-CBC server for PIC-IoT OLED")
    parser.add_argument("image", nargs="?", help="Optional image file (PNG/JPG/BMP) to display on OLED")
    parser.add_argument("--invert", action="store_true", help="Invert black/white")
    parser.add_argument("--no-dither", action="store_true", help="Use simple 128 threshold instead of dithering")
    parser.add_argument("--pin-pubkey", help="Expected 64-byte ATECC608A P-256 public key (128 hex chars)")
    args = parser.parse_args()

    pinned_pubkey = None
    if args.pin_pubkey:
        pinned_pubkey = bytes.fromhex(args.pin_pubkey.strip())
        if len(pinned_pubkey) != 64:
            raise SystemExit("--pin-pubkey must be exactly 64 bytes (128 hex chars)")

    if args.image:
        image_fb = load_image_to_sh1106(args.image, invert=args.invert, dither=not args.no_dither)
        print(f"Loaded image: {args.image} ({len(image_fb)}B SH1106 framebuffer)")
    else:
        image_fb = make_demo_framebuffer()
        print(f"Using built-in padlock demo bitmap ({len(image_fb)}B)")

    print(f"Listening on {HOST}:{PORT} ...")
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((HOST, PORT))
        srv.listen(1)

        while True:
            conn, addr = srv.accept()
            with conn:
                try:
                    handle_client(conn, addr, image_fb, pinned_pubkey)
                except (ConnectionError, ValueError) as exc:
                    print(f"[-] Session ended: {exc}")


if __name__ == "__main__":
    main()
