import argparse
import socket
import hashlib
import struct
import os
import time
from datetime import datetime

DEFAULT_MTU = 1500
DEFAULT_CHUNK = 1454  # первоначальная идея, будет скорректирована автоматически
HEADER_LEN = 14       # offset(8) + data_len(4) + file-idx(2)
DIGEST_LEN = 32

# Пропускная способность: 100 Mbps
TARGET_BPS = 100_000_000 // 8  # байт в секунду

# Прогнозируемые заголовки сетевого уровня
IP_HEADER_LEN = 20
UDP_HEADER_LEN = 8

def log(logf, msg):
    t = datetime.now().strftime('%Y-%m-%d %H:%M:%S')
    line = f"[{t}] {msg}"
    print(line)
    if logf:
        logf.write(line + "\n")
        logf.flush()

def main():
    parser = argparse.ArgumentParser(description="UDP multi-file file sender with throughput cap and logging")
    parser.add_argument('files', nargs='+', help='Paths to input files to send')
    parser.add_argument('--dest-ip', default='192.168.0.254', help='Client IP address')
    parser.add_argument('--dest-port', type=int, default=9000, help='Client UDP port')
    parser.add_argument('--chunk', type=int, default=DEFAULT_CHUNK, help='Chunk size (bytes of data per block)')
    parser.add_argument('--mtu', type=int, default=DEFAULT_MTU, help='MTU (for sanity, default 1500)')
    parser.add_argument('--log', default='transfer.log', help='Log file path')
    args = parser.parse_args()

    # Подготовка файлов
    file_infos = []
    for idx, path in enumerate(args.files):
        if not os.path.isfile(path):
            print(f"Warning: skip non-existent file {path}")
            continue
        name = os.path.basename(path)
        size = os.path.getsize(path)
        file_infos.append({
            'idx': idx,
            'path': path,
            'name': name,
            'size': size
        })

    if not file_infos:
        print("No valid files to send.")
        return

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dest = (args.dest_ip, args.dest_port)

    # Логгер
    logf = open(args.log, 'a', encoding='utf-8')
    log(logf, f"Starting transfer to {dest[0]}:{dest[1]}. Files: {len(file_infos)}. MTU={args.mtu}")

    # Манфест: MULTI + число файлов
    sock.sendto(b'MULTI' + struct.pack('<H', len(file_infos)), dest)
    log(logf, f"Sent manifest: {len(file_infos)} files")

    for info in file_infos:
        name_bytes = info['name'].encode('utf-8')
        meta = b'FILE' + struct.pack('<H', info['idx']) + struct.pack('<H', len(name_bytes)) \
               + name_bytes + struct.pack('<Q', info['size'])
        sock.sendto(meta, dest)
        log(logf, f"Sent meta for file #{info['idx']}: {info['name']} ({info['size']} bytes)")

    # Определяем корректный CHUNK_SIZE с учётом MTU
    MTU = max(40, int(args.mtu))  # минимизируем риск некорректного MTU
    CHUNK_MAX = max(1, MTU - (IP_HEADER_LEN + UDP_HEADER_LEN + HEADER_LEN + DIGEST_LEN))
    CHUNK_SIZE = max(1, min(int(args.chunk), CHUNK_MAX))
    if CHUNK_SIZE != int(args.chunk):
        log(logf, f"CHUNK_SIZE ограничен до MTU: наибольшее допустимое значение = {CHUNK_MAX}. Используем {CHUNK_SIZE} байтов.")

    # Прямой цикл отправки с лимитом скорости
    start_time = time.time()
    bytes_sent = 0

    for info in file_infos:
        idx = info['idx']
        path = info['path']
        size = info['size']
        with open(path, 'rb') as fh:
            offset = 0
            while offset < size:
                to_read = min(CHUNK_SIZE, size - offset)
                chunk = fh.read(to_read)
                data_len = len(chunk)

                block_header = struct.pack('<H', idx) + struct.pack('<Q', offset) + struct.pack('<I', data_len)
                digest = hashlib.sha256(chunk).digest()
                packet = block_header + chunk + digest

                sock.sendto(packet, dest)
                bytes_sent += len(packet)

                # Rate limiting
                elapsed = time.time() - start_time
                if elapsed > 0:
                    current_bps = bytes_sent / elapsed
                    if current_bps > TARGET_BPS:
                        sleep_time = (bytes_sent / TARGET_BPS) - elapsed
                        if sleep_time > 0:
                            time.sleep(min(sleep_time, 0.05))

                offset += data_len

                # Прогресс логирования
                if (offset // CHUNK_SIZE) % 50 == 0:
                    log(logf, f"File #{idx} progress: {offset}/{size} bytes sent")

    sock.sendto(b'DONE', dest)
    total_time = time.time() - start_time
    log(logf, f"Transfer finished. Total bytes sent: {bytes_sent}. Time: {total_time:.2f}s. Avg rate: {bytes_sent/total_time if total_time>0 else 0:.2f} B/s")
    logf.close()
    sock.close()

if __name__ == '__main__':
    main()