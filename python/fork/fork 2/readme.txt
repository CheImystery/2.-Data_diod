Сервер:
Пример: python server.py "C:\path\к\файлу1.txt" "C:\path\к\файлу2.bin" --dest-ip 192.168.1.50 --dest-port 7777
Можно указать дополнительные опции, например размер чанка (--chunk).

Клиент:
Пример: python client.py -o C:\output --port 7777
Или: python client.py -o .\output --port 7777 (если запускаете из PowerShell/CMD в текущей директории)