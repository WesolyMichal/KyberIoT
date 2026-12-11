import socket

HOST = "0.0.0.0"
PORT = 5000


def get_local_ips():
    ips = set()
    try:
        hostname = socket.gethostname()
        for info in socket.getaddrinfo(hostname, None, socket.AF_INET):
            ips.add(info[4][0])
    except OSError:
        pass
    return sorted(ips)


def main():
    print("Local IPv4 addresses on this PC:", get_local_ips())
    print(f"Listening on {HOST}:{PORT} ... (allow Python through Windows Firewall if prompted)")

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((HOST, PORT))
        srv.listen(1)

        while True:
            conn, addr = srv.accept()
            print(f"[+] Connected by {addr[0]}:{addr[1]}")
            with conn:
                while True:
                    data = conn.recv(1024)
                    if not data:
                        print("[-] Client disconnected")
                        break
                    print(f"[RX] {data!r}")
                    reply = b"ACK: " + data
                    conn.sendall(reply)
                    print(f"[TX] {reply!r}")


if __name__ == "__main__":
    main()
