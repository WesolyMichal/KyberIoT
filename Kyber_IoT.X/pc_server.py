import argparse
import os
import queue
import select
import socket
import struct
import threading
import time
import zlib
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, padding, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from kyber_py.ml_kem import ML_KEM_512

HOST = "0.0.0.0"
PORT = 5000

MSG_PK = 0x01
MSG_CT = 0x02
MSG_AES_MSG = 0x03
MSG_IMAGE_PAGE = 0x04
MSG_PK_SIG = 0x05
MSG_CT_SIG = 0x07

DEFAULT_PC_KEY_FILE = "pc_key.pem"
DEFAULT_PC_PUBKEY_HEADER = os.path.join("my_files", "pc_pubkey.h")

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


def sign_ecdsa_p256_raw(priv_key: ec.EllipticCurvePrivateKey, message: bytes) -> bytes:
    """Sign message with PC P-256 private key, returning raw 64-byte (r || s) for ATECC608A."""
    der_sig = priv_key.sign(message, ec.ECDSA(hashes.SHA256()))
    r, s = decode_dss_signature(der_sig)
    return r.to_bytes(32, "big") + s.to_bytes(32, "big")


def export_pc_pubkey_header(priv_key: ec.EllipticCurvePrivateKey, header_path: str) -> None:
    nums = priv_key.public_key().public_numbers()
    raw64 = nums.x.to_bytes(32, "big") + nums.y.to_bytes(32, "big")
    lines = []
    for i in range(0, 64, 8):
        chunk = ", ".join(f"0x{b:02X}" for b in raw64[i : i + 8])
        lines.append(f"    {chunk},")
    body = "\n".join(lines)
    content = (
        "#ifndef PC_PUBKEY_H\n"
        "#define PC_PUBKEY_H\n\n"
        "#include <stdint.h>\n\n"
        "/* Auto-generated by pc_server.py --gen-pc-key (raw P-256 X||Y, big-endian). */\n"
        "#define PC_PUBKEY_CONFIGURED 1\n\n"
        "static const uint8_t PC_PUBKEY[64] = {\n"
        f"{body}\n"
        "};\n\n"
        "#endif /* PC_PUBKEY_H */\n"
    )
    os.makedirs(os.path.dirname(header_path) or ".", exist_ok=True)
    with open(header_path, "w", encoding="utf-8") as f:
        f.write(content)


def load_or_create_pc_key(key_path: str, header_path: str, force_gen: bool = False) -> ec.EllipticCurvePrivateKey:
    if force_gen or not os.path.exists(key_path):
        priv_key = ec.generate_private_key(ec.SECP256R1())
        pem = priv_key.private_bytes(
            encoding=serialization.Encoding.PEM,
            format=serialization.PrivateFormat.PKCS8,
            encryption_algorithm=serialization.NoEncryption(),
        )
        with open(key_path, "wb") as f:
            f.write(pem)
        export_pc_pubkey_header(priv_key, header_path)
        print(f"[KEY] Generated new PC P-256 keypair: {key_path} -> {header_path}")
        print("[KEY] Rebuild & flash the PIC-IoT WG firmware so it trusts this PC key!")
        return priv_key

    with open(key_path, "rb") as f:
        return serialization.load_pem_private_key(f.read(), password=None)


def console_reader(cmd_queue: queue.Queue) -> None:
    """Read image commands in the background so SW0 disconnects are noticed immediately."""
    while True:
        try:
            line = input()
        except EOFError:
            break
        cmd_queue.put(line.strip())


def handle_client(
    conn: socket.socket,
    addr,
    default_image: str | None,
    invert: bool,
    dither: bool,
    pinned_pubkey: bytes | None,
    pc_priv_key: ec.EllipticCurvePrivateKey,
    cmd_queue: queue.Queue,
) -> bool:
    """Handle one secured session. Returns False if the user requested quit."""
    print(f"[+] Connected by {addr[0]}:{addr[1]}")

    # Drain any stale commands entered before connection
    while not cmd_queue.empty():
        try:
            cmd_queue.get_nowait()
        except queue.Empty:
            break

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
        raise ValueError("Device public key does not match pinned key!")

    try:
        verify_ecdsa_p256(dev_pubkey, dev_sig, ek)
    except InvalidSignature as exc:
        raise ValueError("ECDSA signature verification FAILED!") from exc
    if pinned_pubkey is not None:
        print("[SIG] ECDSA P-256 signature VALID (matches pinned key)")
    else:
        print("[SIG] ECDSA P-256 signature VALID (WARNING: no pinned key loaded!)")

    # 2. Encapsulate shared secret & send ciphertext (ct = 768 bytes)
    ss, ct = ML_KEM_512.encaps(ek)
    aes_key = ss[:16]
    print(f"[KEM] Shared secret: {ss.hex()}")
    print(f"[KEM] AES-128 key:   {aes_key.hex()}")
    send_frame(conn, MSG_CT, ct)
    ct_sig = sign_ecdsa_p256_raw(pc_priv_key, ek + ct)
    send_frame(conn, MSG_CT_SIG, ct_sig)
    print(f"[KEM] Sent ct ({len(ct)}B) + PC ECDSA signature ({len(ct_sig)}B)")

    # 3. Receive encrypted hello message from PIC-IoT
    msg_type, payload = recv_frame(conn)
    if msg_type != MSG_AES_MSG:
        raise ValueError(f"Expected MSG_AES_MSG, got type={msg_type}")
    plaintext = aes128_cbc_decrypt(aes_key, payload)
    print(f"[AES RX] {plaintext.decode('utf-8', errors='replace')}")

    # 4. Send initial encrypted 128x64 image
    def load_fb(path: str | None) -> bytes:
        if path:
            return load_image_to_sh1106(path, invert=invert, dither=dither)
        return make_demo_framebuffer()

    current_path = default_image
    send_encrypted_image(conn, aes_key, load_fb(current_path))
    print("[IMG TX] Done!")
    print("\nType an image path to send (Enter = resend current, 'demo' = padlock, 'q' = quit):")

    # 5. Interactive loop: send new pictures or detect SW0 reconnect immediately
    while True:
        # Check if the board disconnected (e.g. SW0 pressed)
        readable, _, _ = select.select([conn], [], [], 0.1)
        if readable:
            data = conn.recv(1, socket.MSG_PEEK)
            if not data:
                raise ConnectionError("Board disconnected (SW0 / reset)")
            # Drain unexpected data
            conn.recv(1024)

        try:
            cmd = cmd_queue.get_nowait()
        except queue.Empty:
            continue

        if cmd.lower() == "q":
            return False

        if cmd == "":
            target = current_path
        elif cmd.lower() == "demo":
            target = None
        else:
            target = cmd.strip('"').strip("'")

        try:
            fb = load_fb(target)
        except Exception as exc:
            print(f"[!] Could not load image '{target}': {exc}")
            print("Type an image path to send (Enter = resend current, 'demo' = padlock, 'q' = quit):")
            continue

        current_path = target
        label = target if target else "built-in padlock demo"
        print(f"[IMG] Sending {label} ...")
        send_encrypted_image(conn, aes_key, fb)
        print("[IMG TX] Done! (Enter = resend, path = new image, 'demo' = padlock, 'q' = quit)")


def load_pubkey_from_file(path: str) -> bytes:
    """Read a 64-byte P-256 public key (128 hex chars) from a .txt or .csv file.

    Ignores blank lines and '#' comments. Supports plain hex, 'key=hex', or 'label,hex'.
    """
    with open(path, "r", encoding="utf-8") as f:
        for raw in f:
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            if "," in line:
                line = line.split(",", 1)[1].strip()
            elif "=" in line:
                line = line.split("=", 1)[1].strip()
            # Skip CSV header row if present
            try:
                key_bytes = bytes.fromhex(line)
            except ValueError:
                continue
            if len(key_bytes) != 64:
                raise ValueError(f"Expected 64-byte key (128 hex chars) in {path}, got {len(key_bytes)} bytes")
            return key_bytes
    raise ValueError(f"No valid 128-hex-char public key found in {path}")


def main() -> None:
    parser = argparse.ArgumentParser(description="ML-KEM-512 + AES-128-CBC server for PIC-IoT OLED")
    parser.add_argument("image", nargs="?", help="Optional image file (PNG/JPG/BMP) to display on OLED")
    parser.add_argument("--invert", action="store_true", help="Invert black/white")
    parser.add_argument("--no-dither", action="store_true", help="Use simple 128 threshold instead of dithering")
    parser.add_argument("--pin-pubkey", help="Expected 64-byte ATECC608A P-256 public key (128 hex chars)")
    parser.add_argument(
        "--pubkey-file",
        default="credentials.txt",
        help="File containing pinned 64-byte P-256 public key (default: credentials.txt)",
    )
    parser.add_argument(
        "--pc-key",
        default=DEFAULT_PC_KEY_FILE,
        help="PC ECDSA P-256 private key PEM file (default: pc_key.pem)",
    )
    parser.add_argument(
        "--pc-header",
        default=DEFAULT_PC_PUBKEY_HEADER,
        help="Output C header path for PC public key (default: my_files/pc_pubkey.h)",
    )
    parser.add_argument(
        "--gen-pc-key",
        action="store_true",
        help="Generate a new PC P-256 keypair, export my_files/pc_pubkey.h, and exit",
    )
    args = parser.parse_args()

    if args.gen_pc_key:
        load_or_create_pc_key(args.pc_key, args.pc_header, force_gen=True)
        return

    pc_priv_key = load_or_create_pc_key(args.pc_key, args.pc_header, force_gen=False)
    print(f"PC signing key loaded from: {args.pc_key}")

    pinned_pubkey = None
    if args.pin_pubkey:
        pinned_pubkey = bytes.fromhex(args.pin_pubkey.strip())
        if len(pinned_pubkey) != 64:
            raise SystemExit("--pin-pubkey must be exactly 64 bytes (128 hex chars)")
        print("Pinned pubkey source: --pin-pubkey")
    elif os.path.exists(args.pubkey_file):
        try:
            pinned_pubkey = load_pubkey_from_file(args.pubkey_file)
            print(f"Pinned pubkey loaded from: {args.pubkey_file}")
        except ValueError as exc:
            raise SystemExit(f"Invalid pubkey file: {exc}")
    else:
        print(f"[!] {args.pubkey_file} not found — running unpinned until you create it")

    if args.image:
        load_image_to_sh1106(args.image, invert=args.invert, dither=not args.no_dither)
        print(f"Initial image: {args.image}")
    else:
        print("Initial image: built-in padlock demo bitmap")

    cmd_queue: queue.Queue = queue.Queue()
    threading.Thread(target=console_reader, args=(cmd_queue,), daemon=True).start()

    print(f"Listening on {HOST}:{PORT} ...")
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((HOST, PORT))
        srv.listen(1)

        keep_running = True
        while keep_running:
            conn, addr = srv.accept()
            with conn:
                try:
                    keep_running = handle_client(
                        conn,
                        addr,
                        args.image,
                        args.invert,
                        not args.no_dither,
                        pinned_pubkey,
                        pc_priv_key,
                        cmd_queue,
                    )
                except (ConnectionError, ValueError, OSError) as exc:
                    print(f"[-] Session ended: {exc}")


if __name__ == "__main__":
    main()
