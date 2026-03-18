#!/usr/bin/env python3
# server.py (с поддержкой нескольких файлов)

import argparse
import socket
import hashlib
import struct
import os
import time

CHUNK_SIZE_DEFAULT = 1400  # полезная часть данных в блоке (мягкий лимит)

def main():
    parser = argparse.ArgumentParser(description="UDP multi-file file sender")
    parser.add_argument('files', nargs='+', help='Paths to input files to send')
    parser.add_argument('--dest-ip', default='127.0.0.1', help='Client IP address')
    parser.add_argument('--dest-port', type=int, default=7777, help='Client UDP port')
    parser.add_argument('--chunk', type=int, default=CHUNK_SIZE_DEFAULT, help='Chunk size (data portion)')
    args = parser.parse_args()

    # Собираем метаданные файлов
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

    CHUNK_SIZE = max(1, int(args.chunk))
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    dest = (args.dest_ip, args.dest_port)

    # 1) отправляем маніфест: MULTI + номер файлов
    sock.sendto(b'MULTI' + struct.pack('<H', len(file_infos)), dest)

    # 2) отправляем для каждого файла метаданные: FILE + idx + name_len + name + size
    for info in file_infos:
        name_bytes = info['name'].encode('ascii', errors='ignore')
        meta = b'FILE' + struct.pack('<H', info['idx']) + struct.pack('<H', len(name_bytes)) \
               + name_bytes + struct.pack('<Q', info['size'])
        sock.sendto(meta, dest)

    # 3) отправляем данные блоками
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

                # блок: file_idx(2) + offset(8) + data_len(4) + data + sha256(data)
                block_header = struct.pack('<H', idx) + struct.pack('<Q', offset) + struct.pack('<I', data_len)
                digest = hashlib.sha256(chunk).digest()
                packet = block_header + chunk + digest

                sock.sendto(packet, dest)
                offset += data_len
                time.sleep(0.001)  # небольшая задержка, чтобы сеть не переполнить

    # 4) сигнал завершения
    sock.sendto(b'DONE', dest)
    print("Server finished sending.")
    sock.close()

if __name__ == '__main__':
    main()