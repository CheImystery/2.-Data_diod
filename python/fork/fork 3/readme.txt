По умолчанию сервер отправляет на 192.168.0.254:9000.
По умолчанию клиент слушает на порту 9000.

ограничение пропускной способности до 100 Мбит/с, корректный расчёт CHUNK_SIZE и логирование.


Как запускать

Сервер (сами файлы можно менять; IP и порт уже по умолчанию):
python3 server.py /path/file1 /path/file2
или явно: python3 server.py /path/file1 /path/file2 --dest-ip 192.168.0.254 --dest-port 9000

Клиент:
python3 client.py -o ./output
или явно: python3 client.py -o ./output --port 9000