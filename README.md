# TerMess

Консольный мессенджер на C++17 для Linux и macOS. В гостевом режиме можно переписываться в локальной сети. Режим с учётными записями хранит профили и личную переписку в SQLite.

## Сборка и быстрый запуск

Нужны компилятор C++17, GNU Make и SQLite 3.31 или новее с заголовками для разработки. На Debian и Ubuntu установите `libsqlite3-dev`. На macOS установите инструменты командной строки Xcode с SDK.

```bash
make -j2
./build/termess-server
```

В двух других терминалах выполните `./build/termess-client alice` и `./build/termess-client bob`. В терминале Alice введите `/msg bob Привет!`. Bob увидит `alice: Привет!`. Команда `/quit` или Ctrl+D завершает клиент, `/help` показывает список команд.

| Что сделать | Команда клиента |
| --- | --- |
| Отправить сообщение с ID и статусами | `/send bob Привет!` |
| Подтвердить прочтение | `/read ID` |
| Ответить, отредактировать, удалить | `/reply bob ID Текст`, `/edit ID Текст`, `/delete ID` |
| Вступить в комнату и написать в неё | `/join team`, `/post team Привет всем` |
| Узнать статус и найти пользователя | `/who bob`, `/find bo` |
| Изменить собственный статус | `/status away` |
| Посмотреть профиль и историю с Bob | `/profile bob`, `/history bob` |

## Подключение через LAN или Wi-Fi

Подключите устройства к одной сети. Пусть у устройства с сервером IPv4-адрес `192.168.1.20`. На нём запустите `./build/termess-server 5555 192.168.1.20 32`. На втором устройстве запустите `./build/termess-client bob 5555 192.168.1.20`. Точка доступа должна допускать связь между клиентами, а файрвол — входящий TCP на выбранном порту.

Синтаксис сервера — `termess-server [port [bind-ipv4 [max-clients [database]]]]`. По умолчанию это `5555`, `127.0.0.1` и до 64 соединений, допустимый лимит — от 1 до 1024. Параметры клиента — `termess-client nickname [port [server-ipv4]]`. Гостевой LAN-режим передаёт сообщения открытым текстом. Используйте доверенную сеть.

## Аккаунты и история

Запустите сервер на `127.0.0.1` с файлом базы. При первом запуске создайте отдельный ключ для каждого аккаунта. Последующие запуски используют эти файлы.

```bash
umask 077
mkdir -p termess-data
(set -C; openssl rand -hex 32 > termess-data/alice.key)
(set -C; openssl rand -hex 32 > termess-data/bob.key)
./build/termess-server 5555 127.0.0.1 64 termess-data/messages.db
```

Затем запустите клиенты в отдельных терминалах.

```bash
TERMESS_DEVICE_KEY_FILE=termess-data/alice.key ./build/termess-client alice
TERMESS_DEVICE_KEY_FILE=termess-data/bob.key ./build/termess-client bob
```

При первом входе сервер привязывает ключ к нику. Последующие входы требуют тот же ключ. Установите имя командой `/setprofile display Алиса`, био командой `/setprofile bio Разрабатываю TerMess` и URL аватара командой `/setprofile avatar https://example.org/alice.png`. Профиль показывает URL аватара текстом. Личные сообщения между аккаунтами попадают в историю, включая сообщения адресату вне сети после регистрации обоих аккаунтов. Команда `/history bob` возвращает последние 20 записей.

## Документация

- [Архитектура](docs/ARCHITECTURE.md)
- [Сетевой протокол](docs/PROTOCOL.md)
- [Тестирование](docs/TESTING.md)
- [Доклад для защиты](docs/REPORT.md) и [слайды](docs/DEFENSE.html). Сохраните HTML и откройте его в браузере.

## Команда

- Близнюк — frontend и testing
- Деревяшкин — marketing и backend
- Курленя — backend

## Дорожная карта

[TerMess Roadmap в GitHub Projects](https://github.com/users/offZenimo/projects/1/views/1)
