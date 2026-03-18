import socket
import hashlib
import struct
import os
import time

CLIENT_IP = "127.0.0.1"
CLIENT_PORT = 7777

SOURCE_FILE = "output.txt"  # файл для отправки
CHUNK_SIZE = 1350           # полезная часть данных в блоке
OUTPUT_DIR = "./output"     # путь на клиенте (приёмник создаёт файл)

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

# Подготовка файла
if not os.path.exists(SOURCE_FILE):
    raise SystemExit(f"Source file not found: {SOURCE_FILE}")

# Определяем размер и имя файла
total_size = os.path.getsize(SOURCE_FILE)
basename = os.path.basename(SOURCE_FILE)
name_bytes = basename.encode('ascii', errors='ignore')
name_len = len(name_bytes)

# 1) Отправляем заголовок: HDR0 + total_size (Q) + name_len (H) + имя файла
header = b'HDR0' + struct.pack('<Q', total_size) + struct.pack('<H', name_len) + name_bytes
sock.sendto(header, (CLIENT_IP, CLIENT_PORT))

# 2) Отправляем данные блоками
offset = 0
with open(SOURCE_FILE, 'rb') as f:
    while offset < total_size:
        to_read = min(CHUNK_SIZE, total_size - offset)
        chunk = f.read(to_read)
        data_len = len(chunk)

        # Заголовок блока: offset (Q) + data_len (I)
        block_header = struct.pack('<Q I', offset, data_len)

        # Целостность блока: sha256(chunk)
        digest = hashlib.sha256(chunk).digest()

        packet = block_header + chunk + digest
        sock.sendto(packet, (CLIENT_IP, CLIENT_PORT))

        offset += data_len
        time.sleep(0.001)  # небольшая задержка, чтобы не тупить сеть

print("Server finished sending.")
sock.close()