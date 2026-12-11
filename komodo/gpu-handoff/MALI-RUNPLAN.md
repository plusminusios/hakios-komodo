# Mali MCU bring-up — отчёт и план заезда (16.11.2026, ночь, телефон был выключен)

## Главная находка
Шим открывал S2MPU ГПУ по регистровой карте V1/V2 (android13), а в телефоне V9 (VERSION=0x90000000).
Настоящий драйвер Pixel 9 (google-modules/soc/gs, ветка android-gs-caimito-6.1-android15,
`drivers/soc/google/pkvm-s2mpu/common/{kvm_s2mpu.h,hyp/s2mpu.c,hyp/io-mpt-s2mpu.c}`) делает иначе:

| | что делал шим | что делает сток на V9 |
|---|---|---|
| привязка VID к контексту | не делал | `CONTEXT_CFG_VALID_VID` (0x104) ПЕРЕД L1ENTRY; без неё записи L1ENTRY игнорируются |
| CTRL0 (0x0) | 0 или 0x7 как «ENABLE» | бит 0 = DIS_CHK_S1L1PTW, не ENABLE; сток пишет 0 |
| включение защиты | — | `PROT_EN_PER_VID_SET` (0x50) = 0xFF |
| барьер инвалидации | не делал | 1 → 0x102C, ждать бит 0 в 0x1030, затем STATUS |
| прочее | — | 0x70 = 0xFF (DECERR), 0x20 = 0xFF (IRQ), 0x10 = 0 |

Вывод: оба заезда, которыми S2MPU был «исключён», ничего в нём не открывали. S2MPU снова
главный подозреваемый для bus fault AS0 (MMU RAWSTAT 0x00010000, FAULTSTATUS 0).
Смещения L1ENTRY (0x4000/0x4004 + vid*0x200 + gb*8) и значение RW-1G = 0x6 у нас были верные.

## Что собрано (ничего не проверено на телефоне)
Все образы в `xnu-linux/out/`, boot-args как в заезде user-1115-2157, `mali=5`, без `mali_reset`.

| образ | шим | добавка в boot-args |
|---|---|---|
| `xnu-mali-a-stocklike.img` | стоковая последовательность V9, без EL3 | — |
| `xnu-mali-a-dump-stocklike.img` | то же | `mali_s2dump=1` |
| `xnu-mali-b-stocklike.img` | V9 + PROTECTION_SET(PROT_G3D) `0x82002010` + PPCFW_RESTORE `0x8200211c` | — |
| `xnu-mali-b-coh-stocklike.img` | то же, что b | `mali_coh=0` (ACE-Lite) |

- Сборка шима: `make G3D_SMC=0|1`. По байтам проверено, что в a/b лежит нужный вариант.
- Обращения шима к S2MPU переживают синхронный abort (vectors.S, `exc_probe_armed`).
- `mali_s2dump=1`: после bus fault ядро читает из EL1 только `FAULT_STATUS` и регистры отказа по VID
  (раньше дамп читал ещё 0x04 и 0x10, которых на V9 нет; на hsi0 именно 0x04 давал abort).
  Может закончиться SError и паникой, поэтому отдельным образом и последним действием.
- При успехе MCU ядро само идёт дальше: GLB handshake и `komodo_csg_bringup`.

## Перепроверка 16.11 утром (без телефона)
- Вызовы EL3 сверены с исходником стока (`google-modules/gpu`, ветка android-gs-caimito-6.1-android15,
  `mali_kbase/platform/pixel/pixel_gpu_power.c:295-305`): после включения доменов TOP/CORES и
  `pm_runtime_get_sync(kbdev->s2mpu_dev)` идут `PROTECTION_SET(0, PROT_G3D, ENABLE)` и
  `SMC_DRM_G3D_PPCFW_RESTORE(0,0,0)`. Образ b делает ровно это и в том же порядке.
  При выключении сток зовёт `PPCFW_OFF` и `PROTECTION_SET(..., DISABLE)`, то есть состояние PPCFW
  теряется вместе с питанием домена и восстанавливается только этим вызовом.
- Комментарий стока «Enable the S2MPU, otherwise all traffic would be allowed through» означает, что
  после сброса S2MPU, скорее всего, пропускает всё. Если в логе `PROT_EN` «as ABL left it» = 0,
  образ a ничего не изменит, и главный кандидат тогда PPCFW (образ b).
- В `start.S` добавлено `msr spsel, #1`: быстрый путь проб в vectors.S стоит во входе SP_ELx, а режим
  стека от загрузчика не был гарантирован. Образы пересобраны в 08:11.

## Что смотреть в логе
1. `shim S2MPU g3d as ABL left it: PROT_EN x CTX_CFG x MPT[0,0] x; refused accesses n`
   - `PROT_EN 00000000` до нашей записи → S2MPU, возможно, вообще не блокировал; тогда виновник не он.
   - `refused accesses` > 0 → какие-то регистры шина не отдала (номера на экране шима).
2. `shim S2MPU g3d (V9 sequence): ... NUM_CONTEXT n CTX_CFG x PROT_EN x MPT[0,0] x`
   - `MPT[0,0] 00000006` → запись легла. `NUM_CONTEXT 0` → привязать VID не к чему.
3. `shim EL3 calls: PROTECTION_SET ret .. PPCFW_RESTORE ret ..` (образы b; 0 = ок).
4. Дальше как раньше: `the MCU answered` или `MMU RAWSTAT 00010000`.

## Порядок
1. **a**. MCU ответил → причина была в S2MPU.
2. Тот же фолт → **a-dump**: если `FAULT_STATUS` ≠ 0, S2MPU всё ещё отказывает, и там же будет адрес и VID.
3. `FAULT_STATUS` = 0 или S2MPU и так был открыт → **b**, затем **b-coh**.
4. Не помогло ничего → TZ-restore домена (`exynos_pd_tz_restore(need_smc=0x1ee10204)`), номер вызова
   не найден, вслепую не слать.

Запуск: `IMG=xnu-linux/out/xnu-mali-a-stocklike.img ./onerun.sh mali-a 240` (без `IMG=` грузится обычный образ).
Только `fastboot boot`. `tegubattery=1` никогда. PMIC не писать.

## Исключено раньше (остаётся в силе)
lomem (<4 ГиБ памяти нет), TRANSCFG/MEMATTR, SysMMU (у Mali нет iommus), wr64, кэш (dc civac реальный),
soft reset, KVA вместо PA (va_to_pa верен).
