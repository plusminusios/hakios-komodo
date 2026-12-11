#!/usr/bin/env python3
"""Разбор заезда: когда ядро замолчало и когда телефон ушёл с шины.

Читает `<журнал>.ts` -- файл с отметками времени хоста, который пишет push-root.py.
Отвечает на вопрос, из-за которого он и появился:

  * зазор около нуля и сразу `rc=-4` -- ядро работало до последнего мгновения, убили
    его снаружи разом;
  * секунда и больше тишины при `rc=-7` -- устройство ещё на шине, а ядро уже молчит,
    то есть процессор встал РАНЬШЕ сброса.

Заодно считает пульс: шаг между тиками и разрывы в нумерации (разрыв = переполнение
64-КиБ кольца консоли, иначе невидимое).

    python3 -I analyze-run.py                 # последний заезд
    python3 -I analyze-run.py logs-phone/night-m16-....txt
"""
import glob, os, re, sys

TICK = re.compile(r"TEGU TICK: up (\d+)\.(\d{3}) #(\d+)")


def main():
    if len(sys.argv) > 1:
        log = sys.argv[1]
    else:
        runs = sorted(glob.glob("logs-phone/night-m*.txt"), key=os.path.getmtime)
        if not runs:
            raise SystemExit("журналов нет")
        log = runs[-1]
    ts = log + ".ts"
    print("журнал: %s" % log)
    if not os.path.exists(ts):
        raise SystemExit("нет файла с отметками %s -- заезд шёл старым push-root.py" % ts)

    lines = open(ts, encoding="utf-8", errors="replace").read().splitlines()
    stamped = []
    notes = []
    for ln in lines:
        parts = ln.split(" ", 1)
        if len(parts) != 2:
            continue
        try:
            t = float(parts[0])
        except ValueError:
            continue
        body = parts[1]
        ours = body.startswith("-- HOST:") or (
            body.startswith("-- ") and any(k in body for k in (
                "device left the bus", "silent ", "stopped reading", "probe #")))
        (notes if ours else stamped).append((t, body))

    if not stamped:
        raise SystemExit("в %s нет строк консоли" % ts)

    t0, tN = stamped[0][0], stamped[-1][0]
    print("строк консоли: %d, принимались %.1f с (%.3f .. %.3f)" % (len(stamped), tN - t0, t0, tN))

    # --- тики: шаг, разрывы нумерации, последний
    ticks = []
    for t, body in stamped:
        m = TICK.search(body)
        if m:
            ticks.append((t, int(m.group(1)) + int(m.group(2)) / 1000.0, int(m.group(3))))
    print()
    if ticks:
        print("тиков принято: %d, номера %d..%d" % (len(ticks), ticks[0][2], ticks[-1][2]))
        missing = (ticks[-1][2] - ticks[0][2] + 1) - len(ticks)
        print("  пропущено номеров: %d%s" % (missing,
              "  <- кольцо консоли переполнялось" if missing else ""))
        gaps = [(ticks[i][2], ticks[i + 1][2]) for i in range(len(ticks) - 1)
                if ticks[i + 1][2] != ticks[i][2] + 1]
        for a, b in gaps[:8]:
            print("    разрыв: #%d -> #%d (потеряно %d)" % (a, b, b - a - 1))
        if len(gaps) > 8:
            print("    ... ещё %d разрывов" % (len(gaps) - 8))
        print("  последний тик: #%d, по часам ядра up %.3f с, принят в %.3f"
              % (ticks[-1][2], ticks[-1][1], ticks[-1][0]))
        # отставание канала: (время хоста) - (время ядра) должно быть почти постоянным
        lag = [t - k for t, k, _ in ticks]
        print("  отставание канала (хост минус часы ядра): от %.3f до %.3f, разброс %.3f с"
              % (min(lag), max(lag), max(lag) - min(lag)))
        if len(lag) > 10:
            print("    в начале %.3f, в конце %.3f -- рост на %.3f с"
                  % (sum(lag[:5]) / 5.0, sum(lag[-5:]) / 5.0,
                     sum(lag[-5:]) / 5.0 - sum(lag[:5]) / 5.0))
    else:
        print("тиков в журнале нет (старое ядро?)")

    # --- тишина и уход с шины
    print()
    for t, body in notes:
        print("  %.3f %s" % (t - t0, body))

    gone = [t for t, b in notes if "device left the bus" in b]
    print()
    print("=== ВЕРДИКТ")
    if not gone:
        print("  телефон с шины не уходил за время наблюдения -- заезд остановлен снаружи")
        return
    g = gone[0]
    gap = g - tN
    print("  последняя строка консоли: %.3f" % tN)
    print("  устройство исчезло:       %.3f" % g)
    print("  ЗАЗОР: %.3f с" % gap)
    probes = [b for t, b in notes if "probe #" in b and t <= g]
    if probes:
        alive = [b for b in probes if "ЯДРО ОТВЕЧАЕТ" in b]
        mute = [b for b in probes if "процессор встал" in b]
        print("  опросов живости во время тишины: %d (с ответом %d, без ответа при живом"
              " устройстве %d)" % (len(probes), len(alive), len(mute)))
        for b in probes:
            print("    %s" % b)
        if not alive and not mute:
            print("  => ни один опрос не застал живое устройство -- ничего не доказано,")
            print("     опрос пришёлся уже на исчезнувший телефон.")
        elif alive:
            print("  => ЯДРО БЫЛО ЖИВО в тишине: умер только наш канал USB,")
            print("     процессор работал. Искать, что убивает передатчик.")
        else:
            print("  => на управляющий запрос ответа НЕ БЫЛО: процессор встал.")
            print("     Искать зависание в ядре.")
    silent = [b for t, b in notes if "silent" in b and t <= g]
    if gap < 0.5 and not silent:
        print("  => ядро отдавало строки до последнего мгновения; убито снаружи разом.")
        print("     Искать надо не зависание, а внешний сброс (питание/ACPM).")
    elif silent:
        print("  => перед сбросом было %d с тишины при живом устройстве (%s)."
              % (int(gap), silent[-1]))
        print("     Значит процессор встал РАНЬШЕ сброса -- искать зависание в ядре.")
    else:
        print("  => зазор есть, но отметок тишины нет; смотреть файл .ts руками.")


main()
