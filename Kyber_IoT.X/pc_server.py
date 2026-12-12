import os
import socket
import struct
from cryptography.hazmat.primitives import padding
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from kyber_py.ml_kem import ML_KEM_512

HOST = "0.0.0.0"
PORT = 5000

MSG_PK = 0x01
MSG_CT = 0x02
MSG_AES_MSG = 0x03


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


def aes128_cbc_encrypt(key16: bytes, plaintext: bytes) -> bytes:
    iv = os.urandom(16)
    padder = padding.PKCS7(128).padder()
    padded = padder.update(plaintext) + padder.finalize()
    cipher = Cipher(algorithms.AES(key16), modes.CBC(iv))
    enc = cipher.encryptor()
    ct = enc.update(padded) + enc.finalize()
    return iv + ct


def aes128_cbc_decrypt(key16: bytes, payload: bytes) -> bytes:
    if len(payload) < 32 or (len(payload) - 16) % 16 != 0:
        raise ValueError(f"Invalid AES-CBC payload length: {len(payload)}")
    iv, ct = payload[:16], payload[16:]
    cipher = Cipher(algorithms.AES(key16), modes.CBC(iv))
    dec = cipher.decryptor()
    padded = dec.update(ct) + dec.finalize()
    print(f"[AES RAW] {padded.hex()} ({padded!r})")
    unpadder = padding.PKCS7(128).unpadder()
    return unpadder.update(padded) + unpadder.finalize()


def handle_client(conn: socket.socket, addr) -> None:
    print(f"[+] Connected by {addr[0]}:{addr[1]}")

    # 1. Receive ML-KEM-512 public key (ek = 800 bytes) from PIC-IoT
    msg_type, ek = recv_frame(conn)
    if msg_type != MSG_PK or len(ek) != 800:
        raise ValueError(f"Expected MSG_PK (800B), got type={msg_type} len={len(ek)}")
    print(f"[KEM] Received ek ({len(ek)}B): {ek[:8].hex()}...")

    # 2. Encapsulate shared secret & send ciphertext (ct = 768 bytes)
    ss, ct = ML_KEM_512.encaps(ek)
    aes_key = ss[:16]
    print(f"[KEM] Shared secret: {ss.hex()}")
    print(f"[KEM] AES-128 key:   {aes_key.hex()}")
    send_frame(conn, MSG_CT, ct)
    print(f"[KEM] Sent ct ({len(ct)}B)")

    # 3. Exchange AES-128-CBC encrypted messages
    while True:
        msg_type, payload = recv_frame(conn)
        if msg_type != MSG_AES_MSG:
            print(f"[!] Unexpected msg_type={msg_type}")
            continue
        plaintext = aes128_cbc_decrypt(aes_key, payload)
        print(f"[AES RX] {plaintext.decode('utf-8', errors='replace')}")

        reply_pt = b"PC_OK: " + plaintext
        reply_enc = aes128_cbc_encrypt(aes_key, reply_pt)
        send_frame(conn, MSG_AES_MSG, reply_enc)
        print(f"[AES TX] {reply_pt.decode('utf-8', errors='replace')}")


def main() -> None:
    print(f"Listening on {HOST}:{PORT} ...")
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((HOST, PORT))
        srv.listen(1)

        while True:
            conn, addr = srv.accept()
            with conn:
                try:
                    handle_client(conn, addr)
                except (ConnectionError, ValueError) as exc:
                    print(f"[-] Session ended: {exc}")


if __name__ == "__main__":
    main()
