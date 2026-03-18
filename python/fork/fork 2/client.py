#!/usr/bin/env python3
# client.py (с поддержкой нескольких файлов)

import socket
import hashlib
import struct
import os
import argparse

def main():
    parser = argparse.ArgumentParser(description="UDP multi-file receiver")
    parser.add_argument('-o', '--output', default='./output', help='Output directory')
    parser.add_argument('--port', type=int, default=7777, help='UDP listening port')
    parser.add_argument('--bind-ip', default='', help='Bind IP (default all interfaces)')
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    bind_addr = (args.bind_ip, args.port)
    sock.bind(bind_addr)

    output_dir = args.output
    os.makedirs(output_dir, exist_ok=True)

    files = {}  # idx -> {'path', 'size', 'recv', 'fh', 'complete'}
    manifest_expected = None
    manifest_received = 0
    total_expected = 0
    total_received = 0
    all_complete = False

    print("Client ready to receive...")

    while True:
        data, addr = sock.recvfrom(4096)

        # DONE сигнал
        if data == b'DONE':
            if all_complete:
                print("\nAll files received. Exiting.")
                break
            else:
                print("\nDONE received but not all files are complete yet.")
                continue

        # Манифест: MULTI + N
        if data[:5] == b'MULTI':
            if len(data) < 7:
                continue
            manifest_expected = struct.unpack('<H', data[5:7])[0]
            manifest_received = 0
            total_expected = 0
            total_received = 0
            print(f"Manifest received: {manifest_expected} files expected.")
            continue

        # Метаданные файла: FILE + idx + name_len + name + size
        if data[:4] == b'FILE':
            if len(data) < 4 + 2 + 2 + 0:  # минимальная длина = 8
                continue
            idx = struct.unpack('<H', data[4:6])[0]
            name_len = struct.unpack('<H', data[6:8])[0]
            name = data[8:8+name_len].decode('ascii', errors='ignore')
            size = struct.unpack('<Q', data[8+name_len:8+name_len+8])[0]

            os.makedirs(output_dir, exist_ok=True)
            out_path = os.path.join(output_dir, name)

            # Создать файл нужного размера
            with open(out_path, 'wb') as f:
                f.truncate(size)
            fh = open(out_path, 'r+b')

            files[idx] = {'path': out_path, 'size': size, 'recv': 0, 'fh': fh, 'complete': False}
            manifest_received += 1
            total_expected += size
            print(f"Prepared file #{idx}: {name} ({size} bytes) -> {out_path}")
            if manifest_expected is not None and manifest_received == manifest_expected:
                print("All file metas received. Starting to accept blocks...")
            continue

        # Блок данных: file_idx(2) + offset(8) + data_len(4) + data + digest(32)
        if len(data) < 14:
            continue
        idx = struct.unpack('<H', data[0:2])[0]
        offset = struct.unpack('<Q', data[2:10])[0]
        data_len = struct.unpack('<I', data[10:14])[0]
        chunk = data[14:14+data_len]
        digest = data[14+data_len:14+data_len+32]

        if idx not in files:
            # Пропускаем сообщения о не-инициализированном файле
            continue

        if hashlib.sha256(chunk).digest() != digest:
            print(f"\nHash mismatch for file {idx} at offset {offset}. Skipping block.")
            continue

        f = files[idx]['fh']
        f.seek(offset)
        f.write(chunk)
        files[idx]['recv'] += len(chunk)
        total_received = sum(fi['recv'] for fi in files.values())

        # Проверяем завершение файла
        if not files[idx]['complete'] and files[idx]['recv'] >= files[idx]['size']:
            files[idx]['complete'] = True
            f.close()
            print(f"\nFile #{idx} complete: {files[idx]['path']}")

        # Прогресс по всем файлам
        print_progress_bar(total_received, total_expected)

        # Проверяем заполненность всех файлов
        if all(fi['complete'] for fi in files.values()) and manifest_received == (manifest_expected or 0):
            all_complete = True
            print("\nAll files have been received. Waiting for DONE...")

    sock.close()

def print_progress_bar(current, total):
    if total <= 0:
        return
    pct = (current / total) * 100
    print(f"\rProgress: {current}/{total} bytes ({pct:.2f}%)", end='', flush=True)

if __name__ == '__main__':
    main()