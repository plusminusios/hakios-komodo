#!/usr/bin/env python3
"""Проверка сборщика консоли из push-root.py на поддельной шине USB.

Зачем: отметки времени в файле `<лог>.ts` существуют ради одного вопроса --
замолчало ли ядро ДО того, как телефон ушёл с шины, или это случилось разом.
Ответ читается по строкам `-- silent ... rc=-7 --` (устройство на шине, но
молчит) против `-- device left the bus, libusb rc=-4 --` сразу за последней
строкой. Ошибиться в такой записи нельзя: заезд стоит десять минут, а неверный
прибор уведёт в сторону на целый день. Поэтому прибор проверяется здесь, на
поддельном libusb и поддельных часах, и телефон для этого не нужен.

    python3 -I test-logsink.py
"""
import ctypes, importlib.util, os, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("pushroot", os.path.join(HERE, "push-root.py"))
pr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pr)                 # защищён if __name__ == "__main__"

TIMEOUT, NO_DEVICE, OK = pr.LIBUSB_ERROR_TIMEOUT, pr.LIBUSB_ERROR_NO_DEVICE, pr.LIBUSB_SUCCESS


class FakeClock(object):
    """Часы, которые идут только когда им велят."""
    def __init__(self):
        self.t = 1000.0

    def time(self):
        return self.t

    def sleep(self, s):
        self.t += s


class FakeBus(object):
    """Отдаёт заранее заданный список ответов: (rc, байты)."""
    def __init__(self, script, clock, ctl=18):
        self.script = list(script)
        self.clock = clock
        self.calls = 0
        self.ctl = ctl            # что вернёт управляющий запрос: >0 ok, <0 отказ
        self.ctl_calls = 0

    def libusb_control_transfer(self, handle, rt, req, val, idx, buf, length, timeout):
        self.ctl_calls += 1
        if self.ctl < 0:
            self.clock.t += timeout / 1000.0      # таймаут съедает время
        return self.ctl

    def libusb_bulk_transfer(self, handle, ep, buf, length, n_ref, timeout_ms):
        self.calls += 1
        rc, data = self.script.pop(0) if self.script else (NO_DEVICE, b"")
        n = n_ref._obj                      # ctypes.byref(x)._obj is x
        if rc == OK and data:
            for i, b in enumerate(data[:length]):
                buf[i] = b
            n.value = len(data[:length])
        else:
            n.value = 0
            self.clock.t += timeout_ms / 1000.0   # таймаут съедает время
        return rc


def run(script):
    clock = FakeClock()
    saved = pr.time
    pr.time = clock
    try:
        path = os.path.join(tempfile.mkdtemp(), "run.txt")
        bus = FakeBus(script, clock)
        log = pr.LogSink(bus, None, path, echo=False)
        while bus.script:
            if log.drain(timeout_ms=100, budget=8) == 0:
                log.note_silence()
                if log.gone:
                    break
                clock.sleep(0.05)
        log.close()
        with open(path, "rb") as fh:
            raw = fh.read()
        with open(path + ".ts", encoding="utf-8") as fh:
            ts = fh.read()
        return raw, ts, log
    finally:
        pr.time = saved


fails = []


def chk(name, cond, extra=""):
    print(("  [ ok ] " if cond else "  [fail] ") + name + (("  " + extra) if not cond else ""))
    if not cond:
        fails.append(name)


print("1. живое ядро: строки получены, устройство исчезает сразу за последней")
raw, ts, log = run([
    (OK, b"TEGU TICK: up 10.000 #40\nTEGU TICK: up 10.250 #41\n"),
    (TIMEOUT, b""),
    (OK, b"TEGU TICK: up 10.500 #42\n"),
    (TIMEOUT, b""),
    (NO_DEVICE, b""),
])
chk("сырой лог побайтово цел", raw == b"TEGU TICK: up 10.000 #40\nTEGU TICK: up 10.250 #41\n"
    b"TEGU TICK: up 10.500 #42\n", repr(raw))
chk("в .ts три строки с отметками", sum(1 for l in ts.splitlines() if "#4" in l) == 3, ts)
chk("уход с шины записан с rc=-4", "device left the bus, libusb rc=-4" in ts, ts)
chk("тишины не отмечено (её не было)", "HOST: silent" not in ts, ts)
chk("признак gone выставлен", log.gone is True)
chk("отметки времени растут",
    [float(l.split()[0]) for l in ts.splitlines()] ==
    sorted(float(l.split()[0]) for l in ts.splitlines()))

print("2. ядро замолчало при живой шине: две секунды тишины, потом сброс")
raw, ts, log = run([
    (OK, b"TEGU TICK: up 20.000 #80\n"),
] + [(TIMEOUT, b"")] * 24 + [
    (NO_DEVICE, b""),
])
notes = [l for l in ts.splitlines() if "HOST: silent" in l]
chk("тишина отмечена хотя бы дважды", len(notes) >= 2, ts)
chk("в отметке тишины стоит rc=-7", all("rc=-7" in l for l in notes), ts)
chk("тишина доросла до ~2 с", any("silent 2." in l or "silent 1.9" in l for l in notes),
    "\n".join(notes))
chk("уход с шины записан после тишины",
    ts.index("device left the bus") > ts.rindex("HOST: silent"), ts)

print("3. итоговая строка в конце всегда есть")
chk("есть строка 'stopped reading'", "stopped reading; last byte" in ts, ts)

print("4. без --log побочный файл не создаётся и ничего не падает")
clock = FakeClock(); saved = pr.time; pr.time = clock
try:
    bus = FakeBus([(OK, b"x\n"), (NO_DEVICE, b"")], clock)
    l2 = pr.LogSink(bus, None, None, echo=False)
    l2.drain(timeout_ms=100, budget=4)
    l2.note_silence()
    l2.close()
    chk("LogSink без файла работает", l2.sfh is None)
finally:
    pr.time = saved

print("5. follow() -- НАСТОЯЩИЙ цикл чтения из push-root.py, не копия")
# Ровно та ошибка, которая стоила заезда m16: правка легла в одну из двух
# одинаковых копий цикла, а тест проверял третью -- свою. Теперь копия одна и
# проверяется она.
clock = FakeClock(); saved = pr.time; pr.time = clock
try:
    import tempfile as _tf, os as _os
    path = _os.path.join(_tf.mkdtemp(), "run.txt")
    script = [(OK, b"TEGU TICK: up 1.000 #1\n")] + [(TIMEOUT, b"")] * 30 + [(NO_DEVICE, b"")] * 50
    bus = FakeBus(script, clock)
    log = pr.LogSink(bus, None, path, echo=False)
    why = pr.follow(log, path)
    log.close()
    ts = open(path + ".ts", encoding="utf-8").read()
    chk("follow() вернул 'gone'", why == "gone", repr(why))
    chk("остановился на первой же ошибке, а не намотал тысячи",
        ts.count("device left the bus") == 1, "записей: %d" % ts.count("device left the bus"))
    chk("успел записать тишину с rc=-7", "silent" in ts and "rc=-7" in ts, ts)
    chk("ответов шины осталось неиспользовано (цикл вышел рано)", len(bus.script) > 40,
        "осталось %d" % len(bus.script))
finally:
    pr.time = saved

print("6. опрос живости во время тишины -- разделитель двух миров")
for ctl, expect, label in ((18, "ЯДРО ОТВЕЧАЕТ", "ядро живо, умер канал"),
                           (-7, "процессор встал", "процессор встал"),
                           (-4, "устройства уже нет", "телефон уже исчез")):
    clock = FakeClock(); saved = pr.time; pr.time = clock
    try:
        import tempfile as _tf, os as _os
        path = _os.path.join(_tf.mkdtemp(), "run.txt")
        script = [(OK, b"TEGU TICK: up 1.000 #1\n")] + [(TIMEOUT, b"")] * 40 + [(NO_DEVICE, b"")] * 20
        bus = FakeBus(script, clock, ctl=ctl)
        log = pr.LogSink(bus, None, path, echo=False)
        log.handle = "фиктивная ручка"      # probe_alive пропускает handle=None
        pr.follow(log, path)
        log.close()
        ts = open(path + ".ts", encoding="utf-8").read()
        chk("[%s] опрос был выполнен" % label, bus.ctl_calls >= 1,
            "вызовов: %d" % bus.ctl_calls)
        chk("[%s] в журнале верный вывод" % label, expect in ts, ts)
        chk("[%s] опросов не больше шести" % label, bus.ctl_calls <= 6,
            "вызовов: %d" % bus.ctl_calls)
    finally:
        pr.time = saved

print()
if fails:
    print("ОТКАЗОВ: %d -- %s" % (len(fails), "; ".join(fails)))
    sys.exit(1)
print("все проверки пройдены")
