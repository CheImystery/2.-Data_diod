import socket
import hashlib
import struct
import os
import argparse
import time
from datetime import datetime

LOG_TIME_WINDOW = 1.0  # секунды для логирования throughput

def main():
    parser = argparse.ArgumentParser(description="UDP multi-file receiver with throughput logging")
    parser.add_argument('-o', '--output', default='./output', help='Output directory')
    parser.add_argument('--port', type=int, default=9000, help='UDP listening port')
    parser.add_argument('--bind-ip', default='', help='Bind IP (default all interfaces)')
    parser.add_argument('--log', default='receive.log', help='Log file path')
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    bind_addr = (args.bind_ip, args.port)
    sock.bind(bind_addr)

    logf = open(args.log, 'a', encoding='utf-8')
    os.makedirs(args.output, exist_ok=True)

    files = {}  # idx -> {'path','size','recv','fh','complete'}
    manifest_expected = None
    manifest_received = 0
    total_expected = 0
    total_received = 0

    log(logf, f"Client ready on {bind_addr}")

    start_time = None
    bytes_since_last_log = 0
    last_log_time = time.time()

    def log(lf, msg):
        t = datetime.now().strftime('%Y-%m-%d %H:%M:%S')
        line = f"[{t}] {msg}"
        print(line)
        if lf:
            lf.write(line + "\n")
            lf.flush()

    while True:
        data, addr = sock.recvfrom(4096)

        # DONE
        if data == b'DONE':
            if all(f['complete'] for f in files.values()) and manifest_expected is not None:
                log(logf, "All files received. Exiting.")
                break
            else:
                log(logf, "DONE received but not all files complete yet.")
                continue

        # MULTI manifest
        if data[:5] == b'MULTI':
            if len(data) < 7:
                continue
            manifest_expected = struct.unpack('<H', data[5:7])[0]
            manifest_received = 0
            total_expected = 0
            total_received = 0
            log(logf, f"Manifest received: {manifest_expected} files expected.")
            continue

        # FILE meta
        if data[:4] == b'FILE':
            # минимальная длина: FILE + idx(2) + name_len(2) + name + size(8)
            if len(data) < 4 + 2 + 2 + 0 + 8:
                continue
            idx = struct.unpack('<H', data[4:6])[0]
            name_len = struct.unpack('<H', data[6:8])[0]
            name = data[8:8+name_len].decode('utf-8', errors='ignore')
            size = struct.unpack('<Q', data[8+name_len:8+name_len+8])[0]

            out_path = os.path.join(args.output, name)
            os.makedirs(os.path.dirname(out_path), exist_ok=True)

            # Создать файл нужного размера
            with open(out_path, 'wb') as f:
                f.truncate(size)
            fh = open(out_path, 'r+b')

            files[idx] = {'path': out_path, 'size': size, 'recv': 0, 'fh': fh, 'complete': False}
            manifest_received += 1
            log(logf, f"Prepared file #{idx}: {name} ({size} bytes) -> {out_path}")

            continue

        # BLOCK: idx(2) + offset(8) + data_len(4) + data + digest
        if len(data) < 14:
            continue
        idx = struct.unpack('<H', data[0:2])[0]
        offset = struct.unpack('<Q', data[2:10])[0]
        data_len = struct.unpack('<I', data[10:14])[0]
        chunk = data[14:14+data_len]
        digest = data[14+data_len:14+data_len+32]

        if idx not in files:
            # Неизвестный файл; пропускаем
            continue

        if hashlib.sha256(chunk).digest() != digest:
            log(logf, f"Hash mismatch for file #{idx} at offset {offset}. Skipping block.")
            continue

        f = files[idx]['fh']
        f.seek(offset)
        f.write(chunk)
        files[idx]['recv'] += len(chunk)

        # Проверка завершения файла
        if not files[idx]['complete'] and files[idx]['recv'] >= files[idx]['size']:
            files[idx]['complete'] = True
            f.close()
            log(logf, f"File #{idx} complete: {files[idx]['path']}")

        # Прогресс по всем файлам
        total_received = sum(fi['recv'] for fi in files.values())
        if start_time is None:
            start_time = time.time()
        now = time.time()
        if now - last_log_time >= LOG_TIME_WINDOW:
            elapsed = now - start_time
            if elapsed > 0:
                bits = total_received * 8
                mbps = (bits / elapsed) / 1_000_000
                log(logf, f"Throughput: {mbps:.2f} Mbps; total {total_received}/{sum(fi['size'] for fi in files.values())} bytes")
            last_log_time = now

        # Проверка завершения всех файлов
        if manifest_expected is not None and manifest_received == manifest_expected and all(fi['complete'] for fi in files.values()):
            log(logf, "All files received and complete.")
            # Дальше ждём DONE, чтобы корректно завершиться
            pass

    sock.close()
    logf.close()

if __name__ == '__main__':
    main()