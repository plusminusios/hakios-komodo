# ГПУ на komodo (Pixel 9 Pro XL, Tensor G4): сводка для передачи

Состояние на 15.11.2026. Проект — порт XNU/iOS 16.5 на Pixel 9 Pro XL, рабочая папка `~/hakios-port`.
Сейчас кадры рисует процессор (программный рендер CoreAnimation в backboardd). ГПУ не используется.

## Правила, которые нельзя нарушать (телефон пользователя)

- Ничего не прошивать и не стирать. Только `fastboot boot` (образ в ОЗУ), через `./ios.sh`.
- Boot-arg `tegubattery=1` — НИКОГДА.
- PMIC не писать. Единственное исключение — бит 7 регистров 0x2E/0x43 через ACPM.
- Заезды на телефоне — только после явного разрешения пользователя.
- S2MPU ГПУ (`0x1EE70000`) не трогать: его держит EL2 (pKVM), чтение +4 даёт SEA.
- В блоке домена питания PMU читаются только +0/+4/+8 (+0x14 → SEA, ESR 0x96000010).

## Что известно про железо (проверено на телефоне, заезды m42/m43)

| что | значение |
|---|---|
| ГПУ | Mali G715 (Valhall arch 11, CSF), `GPU_ID 0xb8a21030` |
| шейдерные ядра | 7, `SHADER_PRESENT 0x1110055` |
| `CSF_ID` | `0x04100412` |
| `AS_PRESENT` / `MMU_FEATURES` | `0xff` / `0x2830` |
| состояние при старте нашего ядра | `RAWSTAT 0x100` (reset completed), MCU выключен |
| регистры | `0x1F000000`, размер `0x1000000` |
| прерывания (DT) | JOB `0x15b`, MMU `0x15c`, GPU `0x15a` |
| питание | pd-g3d `0x15461A80` и pd-embedded_g3d `0x15461C80`: оба уже ВКЛЮЧЕНЫ (CONFIG=1 STATUS=1 OPTION=0x10). У pd-g3d `need_smc = 0x1ee10204` (включать самим пока не нужно) |
| DT | `l2-hash-values = <0x36db6d 0x5b6db6 0>`; полный DTB zumapro: `komodo/research/live/vkb4.dts` |
| прошивка CSF | из стокового vendor: `komodo/research/live/fw/mali_csffw-r48p0..r52p0.bin`; r51p0 как C-массив: `komodo_mali_fw.h`. Формат panthor (magic `0xc3f13a6e`) |

## Что уже есть в коде

- `xnu-linux/xnu-src/xnu-8796.141.3/bsd/dev/komodo_mali.c` — пробник, только чтение (boot-arg `mali=N`, задержка `mali_delay`=60 с, чтобы USB-консоль уже работала):
  - шаг 1: домены питания;
  - шаг 2: идентификация ГПУ (регистры по `panthor_regs.h`).
  Бэкап прошлой версии: `komodo/research/komodo_mali.c.bak-step2`.
- `komodo/research/panthor/` — копия Linux panthor (`drivers/gpu/drm/panthor`), 30 файлов. Это эталон всего драйвера.
- Команда USB-консоли `gpu` читает `GPU_ID` через пробу.
- Userland:
  - `emu/hackios-xnu-kernel/userland/src/eagl.c` (EAGL поверх GL);
  - `gl_osmesa.c`;
  - `inject.c` (ветка `opengl_es`, `gl=1`);
  - сейчас работает программный llvmpipe (`emu/llvmpipe/`).
- Mesa: 25.0.7 (`xnu-deps/build/mesa/`) G715 не знает. Mesa main (27.0-devel, `mesa-main.tar.gz`) знает: `genxml/v11.xml`, `PAN_PROD_ID(11, 8, 2) "G715"`, бэкенд `pan_kmod` → panthor UAPI. Но в main нет OSMesa, нужен EGL surfaceless.
- Образец прослойки вместо libdrm у эталонного порта (Adreno): `tools/mesa/hakios-drm`.

## Чего нет: план работ

1. **Запуск прошивки CSF в MCU** (шаг 3 пробника). НЕ сделан. Эту часть я не писал и не описываю, её надо делать без меня. Эталон в открытом доступе — Linux panthor (копия лежит в `komodo/research/panthor/`). Первая DMA ГПУ заодно покажет, пускает ли S2MPU.
2. **Сервис в ядре по образцу panthor**: буферы (BO), VM_BIND (MMU AS), группы и очереди CSF, tiler heap, syncobj, прерывания JOB/MMU/GPU. Плюс IOKit-класс, который ищет userland: `HakiosGPU` (не IOAccelerator, см. «Дефект 33» в памяти проекта).
3. **Прослойка вместо libdrm** под panthor UAPI, по образцу `tools/mesa/hakios-drm`.
4. **Mesa main, panfrost** — кросс-сборка под iOS. Обёртки компилятора: `emu/llvmpipe/tc/ios-clang*`; injected-библиотеки собирать только ios-clang (xnu-clang даёт platform macos, dyld их не грузит).
5. **eagl.c на EGL** вместо OSMesa; CoreAnimation переключится на GL-путь (`gl=1`).

## Как собирать и проверять

- Ядро: `cd xnu-linux && JOBS=4 nice -n 19 ionice -c3 ./run-build.sh --from 6 > build.log 2>&1`. Признак успеха: `grep -ac "error:" build.log` = 0, `grep -acE "Ошибка|undefined reference" build.log` = 8.
- Проверка бинарника: `komodo/research/blcheck.py`.
- Заезд (только с разрешения): `EXTRA="mali=2" nohup ./ios.sh 40 > logs-phone/ios-run-mNN.out &`.
  - Лог: `logs-phone/night-user-*.txt`.
  - Команды пишутся в `logs-phone/cmd.in` (`reboot` возвращает телефон в Android).
- Корень iOS: `work/rootgl/redwood` → `komodo/tools/repack-root.sh`.
