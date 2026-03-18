# client.py (улучшенная версия)
import socket
import hashlib
import struct
import os

UDP_IP = ""           # слушаем на всех интерфейсах
UDP_PORT = 7777
OUTPUT_DIR = "./output"

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.bind((UDP_IP, UDP_PORT))

os.makedirs(OUTPUT_DIR, exist_ok=True)

total_size = None
file_name = None
out_file = None
bytes_received = 0

print("Client ready to receive…")

while True:
    data, addr = sock.recvfrom(4096)

    # Первый пакет: HDR0 + total_size + name_len + name
    if data[:4] == b'HDR0':
        total_size = struct.unpack('<Q', data[4:12])[0]
        name_len = struct.unpack('<H', data[12:14])[0]
        file_name = data[14:14 + name_len].decode('ascii', errors='ignore')

        out_path = os.path.join(OUTPUT_DIR, file_name)
        # Создаём файл нужного размера
        with open(out_path, 'wb') as f:
            f.truncate(total_size)

        out_file = open(out_path, 'r+b')
        bytes_received = 0

        print(f"Receiving '{file_name}' ({total_size} bytes) -> {out_path}")
        continue  # ждём следующий пакет

    # Остальные пакеты: блок данных
    if total_size is None:
        # Ждём заголовок
        continue

    # Разбор блока: offset (Q) + dataLen (I)
    if len(data) < 12:
        # некорректный пакет
        continue

    offset = struct.unpack('<Q', data[:8])[0]
    data_len = struct.unpack('<I', data[8:12])[0]
    block_data = data[12:12 + data_len]

    # Хэш блока: sha256(block_data)
    digest = data[12 + data_len: 12 + data_len + 32]
    if hashlib.sha256(block_data).digest() != digest:
        # повреждён блок, пропускаем
        continue

    # Запись блока по смещению
    out_file.seek(offset)
    out_file.write(block_data)
    bytes_received += data_len

    # Прогресс
    print(f"\r{bytes_received}/{total_size} bytes "
          f"({(bytes_received/total_size)*100:.2f}%)", end="", flush=True)

    if total_size is not None and bytes_received >= total_size:
        out_file.close()
        print("\nFinished.")
        # Сбрасываем состояние, чтобы можно было начать новый файл
        total_size = None
        file_name = None
        out_file = None