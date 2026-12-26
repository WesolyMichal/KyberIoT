import argparse
import os
import queue
import struct
import threading
import time
import zlib

import paho.mqtt.client as mqtt
from cryptography.exceptions import InvalidSignature
from kyber_py.ml_kem import ML_KEM_512

from pc_server import (
    DEFAULT_PC_KEY_FILE,
    DEFAULT_PC_PUBKEY_HEADER,
    MSG_AES_MSG,
    MSG_CT,
    MSG_CT_SIG,
    MSG_IMAGE_PAGE,
    MSG_PK,
    MSG_PK_SIG,
    OLED_W,
    OLED_PAGES,
    aes128_cbc_decrypt,
    aes128_cbc_encrypt_raw,
    console_reader,
    load_image_to_sh1106,
    load_or_create_pc_key,
    load_pubkey_from_file,
    make_demo_framebuffer,
    sign_ecdsa_p256_raw,
    verify_ecdsa_p256,
)

DEFAULT_BROKER = "broker.hivemq.com"
DEFAULT_PORT = 1883
DEFAULT_TOPIC_PREFIX = "kyberiot/mwes-7f3a9c"


def pack_frame(msg_type: int, payload: bytes) -> bytes:
    return struct.pack("<BH", msg_type, len(payload)) + payload


def unpack_frame(data: bytes) -> tuple[int, bytes]:
    if len(data) < 3:
        raise ValueError(f"Frame too short ({len(data)}B)")
    msg_type, length = struct.unpack("<BH", data[:3])
    if len(data) < 3 + length:
        raise ValueError(f"Truncated frame: expected {length}B, got {len(data) - 3}B")
    return msg_type, data[3 : 3 + length]


class KyberMqttRelay:
    def __init__(
        self,
        broker: str,
        port: int,
        topic_prefix: str,
        pinned_pubkey: bytes | None,
        pc_priv_key,
        default_image: str | None,
        invert: bool,
        dither: bool,
    ) -> None:
        self.broker = broker
        self.port = port
        self.topic_rx = f"{topic_prefix}/pic_to_pc"
        self.topic_tx = f"{topic_prefix}/pc_to_pic"
        self.pinned_pubkey = pinned_pubkey
        self.pc_priv_key = pc_priv_key
        self.current_path = default_image
        self.invert = invert
        self.dither = dither

        self.ek: bytes | None = None
        self.aes_key: bytes | None = None
        self.session_ready = False
        self.lock = threading.Lock()

        if hasattr(mqtt, "CallbackAPIVersion"):
            self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        else:
            self.client = mqtt.Client()

        self.client.on_connect = self.on_connect
        self.client.on_message = self.on_message

    def load_fb(self, path: str | None) -> bytes:
        if path:
            return load_image_to_sh1106(path, invert=self.invert, dither=self.dither)
        return make_demo_framebuffer()

    def publish_frame(self, msg_type: int, payload: bytes) -> None:
        self.client.publish(self.topic_tx, pack_frame(msg_type, payload), qos=0, retain=False)

    def send_encrypted_image(self, path: str | None) -> None:
        with self.lock:
            aes_key = self.aes_key
            ready = self.session_ready
        if not ready or aes_key is None:
            print("[!] No secured session yet — wait for PIC-IoT WG handshake (or press SW0).")
            return

        fb = self.load_fb(path)
        if len(fb) != OLED_W * OLED_PAGES:
            raise ValueError(f"Framebuffer must be {OLED_W * OLED_PAGES} bytes")

        label = path if path else "built-in padlock demo"
        print(f"[IMG] Sending {label} over MQTT...")
        for page in range(OLED_PAGES):
            chunk = fb[page * OLED_W : (page + 1) * OLED_W]
            enc = aes128_cbc_encrypt_raw(aes_key, chunk)
            self.publish_frame(MSG_IMAGE_PAGE, bytes([page]) + enc)
            print(f"[IMG TX] page {page}/7 ({1 + len(enc)}B)")
            time.sleep(0.08)
        print("[IMG TX] Done! (Enter = resend, path = new image, 'demo' = padlock, 'q' = quit)")

    def on_connect(self, client, userdata, flags, reason_code, properties=None) -> None:
        if reason_code == 0:
            print(f"[MQTT] Connected to {self.broker}:{self.port}")
            client.subscribe(self.topic_rx, qos=0)
            print(f"[MQTT] Subscribed to: {self.topic_rx}")
            print(f"[MQTT] Publishing to: {self.topic_tx}")
            print("[MQTT] Waiting for PIC-IoT WG handshake...")
        else:
            print(f"[MQTT] Connection failed: rc={reason_code}")

    def on_message(self, client, userdata, msg) -> None:
        try:
            msg_type, payload = unpack_frame(msg.payload)
        except ValueError as exc:
            print(f"[!] Bad MQTT payload: {exc}")
            return

        if msg_type == MSG_PK:
            if len(payload) != 800:
                print(f"[!] Expected MSG_PK (800B), got {len(payload)}B")
                return
            with self.lock:
                self.ek = payload
                self.aes_key = None
                self.session_ready = False
            print(f"\n[KEM] Received ek ({len(payload)}B): {payload[:8].hex()}... crc32={zlib.crc32(payload):#010x}")
            return

        if msg_type == MSG_PK_SIG:
            with self.lock:
                ek = self.ek
            if ek is None or len(payload) != 128:
                print("[!] Unexpected MSG_PK_SIG (missing ek or bad length)")
                return

            dev_pubkey, dev_sig = payload[:64], payload[64:]
            print(f"[SIG] Device pubkey: {dev_pubkey.hex()}")
            if self.pinned_pubkey is not None and dev_pubkey != self.pinned_pubkey:
                print("[SIG] REJECTED: Device public key does not match pinned key!")
                return
            try:
                verify_ecdsa_p256(dev_pubkey, dev_sig, ek)
            except InvalidSignature:
                print("[SIG] REJECTED: ECDSA signature verification FAILED!")
                return

            if self.pinned_pubkey is not None:
                print("[SIG] ECDSA P-256 signature VALID (matches pinned key)")
            else:
                print("[SIG] ECDSA P-256 signature VALID (WARNING: no pinned key loaded!)")

            ss, ct = ML_KEM_512.encaps(ek)
            with self.lock:
                self.aes_key = ss[:16]
            print(f"[KEM] Shared secret: {ss.hex()}")
            print(f"[KEM] AES-128 key:   {ss[:16].hex()}")

            self.publish_frame(MSG_CT, ct)
            time.sleep(0.05)
            ct_sig = sign_ecdsa_p256_raw(self.pc_priv_key, ek + ct)
            self.publish_frame(MSG_CT_SIG, ct_sig)
            print(f"[KEM] Sent ct ({len(ct)}B) + PC ECDSA signature ({len(ct_sig)}B)")
            return

        if msg_type == MSG_AES_MSG:
            with self.lock:
                aes_key = self.aes_key
            if aes_key is None:
                print("[!] Received MSG_AES_MSG before handshake completed")
                return
            try:
                plaintext = aes128_cbc_decrypt(aes_key, payload)
            except ValueError as exc:
                print(f"[!] AES decrypt failed: {exc}")
                return
            print(f"[AES RX] {plaintext.decode('utf-8', errors='replace')}")
            with self.lock:
                self.session_ready = True

            threading.Thread(target=self.send_encrypted_image, args=(self.current_path,), daemon=True).start()
            return

        print(f"[!] Unknown msg_type={msg_type:#x}")

    def run(self) -> None:
        cmd_queue: queue.Queue = queue.Queue()
        threading.Thread(target=console_reader, args=(cmd_queue,), daemon=True).start()

        self.client.connect(self.broker, self.port, keepalive=60)
        self.client.loop_start()

        try:
            while True:
                try:
                    cmd = cmd_queue.get(timeout=0.2)
                except queue.Empty:
                    continue

                if cmd.lower() == "q":
                    break
                if cmd == "":
                    target = self.current_path
                elif cmd.lower() == "demo":
                    target = None
                else:
                    target = cmd.strip('"').strip("'")

                try:
                    self.load_fb(target)
                except Exception as exc:
                    print(f"[!] Could not load image '{target}': {exc}")
                    continue

                self.current_path = target
                self.send_encrypted_image(target)
        except KeyboardInterrupt:
            pass
        finally:
            self.client.loop_stop()
            self.client.disconnect()


def main() -> None:
    parser = argparse.ArgumentParser(description="ML-KEM-512 + AES-128-CBC MQTT relay for PIC-IoT OLED")
    parser.add_argument("image", nargs="?", help="Optional image file (PNG/JPG/BMP) to display on OLED")
    parser.add_argument("--broker", default=DEFAULT_BROKER, help=f"MQTT broker hostname (default: {DEFAULT_BROKER})")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"MQTT broker port (default: {DEFAULT_PORT})")
    parser.add_argument(
        "--topic-prefix",
        default=DEFAULT_TOPIC_PREFIX,
        help=f"Unique topic prefix matching main.c (default: {DEFAULT_TOPIC_PREFIX})",
    )
    parser.add_argument("--invert", action="store_true", help="Invert black/white")
    parser.add_argument("--no-dither", action="store_true", help="Use simple 128 threshold instead of dithering")
    parser.add_argument("--pin-pubkey", help="Expected 64-byte ATECC608A P-256 public key (128 hex chars)")
    parser.add_argument(
        "--pubkey-file",
        default="credentials.txt",
        help="File containing pinned 64-byte P-256 public key (default: credentials.txt)",
    )
    parser.add_argument("--pc-key", default=DEFAULT_PC_KEY_FILE, help="PC ECDSA P-256 private key PEM file")
    parser.add_argument("--pc-header", default=DEFAULT_PC_PUBKEY_HEADER, help="Output C header path for PC pubkey")
    parser.add_argument("--gen-pc-key", action="store_true", help="Generate PC P-256 keypair and exit")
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
        pinned_pubkey = load_pubkey_from_file(args.pubkey_file)
        print(f"Pinned pubkey loaded from: {args.pubkey_file}")
    else:
        print(f"[!] {args.pubkey_file} not found — running unpinned until you create it")

    if args.image:
        load_image_to_sh1106(args.image, invert=args.invert, dither=not args.no_dither)
        print(f"Initial image: {args.image}")
    else:
        print("Initial image: built-in padlock demo bitmap")

    relay = KyberMqttRelay(
        broker=args.broker,
        port=args.port,
        topic_prefix=args.topic_prefix,
        pinned_pubkey=pinned_pubkey,
        pc_priv_key=pc_priv_key,
        default_image=args.image,
        invert=args.invert,
        dither=not args.no_dither,
    )
    relay.run()


if __name__ == "__main__":
    main()
