#!/usr/bin/env python3
"""R73 的 USB 终端。设备跑 R73 时，连接第二个串口(接口 02)上的 root shell。
  ./r73_term.py              交互终端，Ctrl-] 退出
  ./r73_term.py -c '命令'    执行一条命令，打印输出，返回其退出码
  ./r73_term.py -w           一直等着：等待时显示 R73 的实时日志，安卓起来后自动进入终端，断开后继续等(Ctrl-C 退出)
  ./r73_term.py -l           只看 R73 的实时日志，不进终端(Ctrl-C 退出)
设备内可用: r73keep [秒] 推迟自动重启(默认 3600)；r73reset 立即重启回原系统"""
import argparse, errno, fcntl, glob, os, re, select, signal, struct, sys, termios, time, tty
ESC = 0x1d  # Ctrl-]

def ports():
    """{USB 接口号: 设备节点}；2 = 交互终端，4 = 单条命令"""
    out = {}
    for d in glob.glob('/sys/class/tty/ttyACM*'):
        iface = os.path.realpath(d + '/device')
        rd = lambda p: open(p).read().strip().lower()
        try:
            if rd(iface + '/../idVendor') == '2833' and rd(iface + '/../idProduct') == '5013':
                out[int(rd(iface + '/bInterfaceNumber'), 16)] = '/dev/' + os.path.basename(d)
        except (OSError, ValueError):
            pass
    return out

def find_port(inter):
    p = ports()
    return p.get(2) if inter else p.get(4) or p.get(2)

def open_port(port):
    for left in range(90, -1, -1):  # 电脑上的 ModemManager 会独占新串口约 30 秒
        try:
            fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            break
        except OSError as e:
            if e.errno == errno.ENOENT: return None
            if e.errno not in (errno.EBUSY, errno.EACCES) or not left: sys.exit('打不开 %s: %s' % (port, e.strerror))
            if left == 86: print('[串口被 ModemManager 占用，等它释放……]', file=sys.stderr)
            time.sleep(.5)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        sys.exit(port + ' 正被另一个终端使用')
    tty.setraw(fd); termios.tcflush(fd, termios.TCIOFLUSH)
    return fd

class Log:
    """跟随 caps/ 里最新一轮的日志，并在设备状态变化时提示"""
    DIR = os.path.join(os.path.dirname(os.path.realpath(__file__)), 'caps')
    def __init__(self): self.f = self.key = None; self.state = None; self.part = b''; self.first = True
    def note(self, t): print('\033[1;33m[%s %s]\033[0m' % (time.strftime('%T'), t), flush=True)
    def status(self):
        ids = set()
        for d in glob.glob('/sys/bus/usb/devices/*/idVendor'):
            try:
                if open(d).read().strip() == '2833': ids.add(open(d[:-8] + 'idProduct').read().strip())
            except OSError: pass
        return ('R73 正在运行' if '5013' in ids else '设备在原系统，R73 没有运行，等下一轮启动' if ids
                else 'USB 上看不到设备：正在切换内核，或者 R73 已死机、等待自动重启')
    def poll(self):
        st = self.status()
        if st != self.state: self.state = st; self.note(st)
        try: new = max(glob.glob(self.DIR + '/*_cap.txt'), key=os.path.getmtime); q = os.stat(new)
        except (OSError, ValueError): return
        if self.key != (new, q.st_ino) or q.st_size < self.f.tell():
            if self.f: self.f.close()
            self.f = open(new, 'rb'); self.key = (new, q.st_ino); self.part = b''
            old = self.first and time.time() - q.st_mtime > 10
            self.note('%s %s' % ('上一轮日志的最后几行：' if old else '日志', os.path.basename(new)[:-8]))
            if old: self.f.seek(max(0, q.st_size - 3000)); self.f.readline()
            self.first = False
        *lines, self.part = (self.part + self.f.read()).split(b'\n')
        for l in lines:
            l = re.sub(r'^<\d+>', '', l.decode('utf-8', 'replace').strip('\r\0 '))
            l = re.sub(r'[\x00-\x08\x0b-\x1f]', '', l)
            if l: print(re.sub(r'\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b', '<SERIAL>', l))
        sys.stdout.flush()

def size():
    try:
        r, c, _, _ = struct.unpack('HHHH', fcntl.ioctl(1, termios.TIOCGWINSZ, b'\0' * 8))
        return (r or 24), (c or 80)
    except OSError:
        return 24, 80

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('-c', metavar='命令', dest='cmd'); ap.add_argument('-w', action='store_true', dest='wait')
    ap.add_argument('-l', action='store_true', dest='log')
    ap.add_argument('-t', type=float, default=60, metavar='秒', dest='timeout', help='-c 的超时，默认 60')
    ap.add_argument('--port', help=argparse.SUPPRESS)
    a = ap.parse_args()
    if a.cmd is not None and ('\n' in a.cmd or len(a.cmd.encode()) > 4000):
        sys.exit('-c 的命令必须是单行，且不超过 4000 字节')
    log = Log() if a.log or (a.wait and a.cmd is None) else None
    while a.log: log.poll(); time.sleep(.3)
    told = retry = False
    while True:
        if log: log.poll()
        port = a.port or find_port(a.cmd is None)
        if not port and not a.wait:
            sys.exit('没找到 R73 的终端串口：设备没在跑 R73，或镜像不带终端功能(需 r73z55 及以后)')
        if not port:
            if log: retry = False; time.sleep(.3); continue
            if not told: print('[%s 等待 R73 启动……接通后会自动进入，Ctrl-C 取消]' % time.strftime('%T'), file=sys.stderr); told = True
            time.sleep(1); continue
        fd = open_port(port)
        if fd is None: continue
        try: rc, lost = session(a, fd, port, retry)
        finally: os.close(fd)
        if not a.wait or not (lost or rc in (126, 127)): return rc  # 126/127: 安卓还没起来
        told = told and not lost
        if rc in (126, 127) and log and not retry: log.note('R73 已启动，安卓还没就绪，就绪后自动进入终端')
        retry = rc in (126, 127)
        for _ in range(6): log and log.poll(); time.sleep(.3)

def session(a, fd, port, quiet=False):
    def send(b):
        while b:
            try: b = b[os.write(fd, b):]
            except BlockingIOError: select.select([], [fd], [], 1)
            except OSError: return  # 断开由读取端处理

    inter = a.cmd is None
    if inter:
        send(b'\x1dN%d;%d\n' % size())
        if not quiet and not a.wait: print('[已连接 %s，Ctrl-] 退出]\r' % port)
    else:
        send(b'\x1dC' + a.cmd.encode() + b'\n')
    use_in = inter and sys.stdin.isatty()
    old = termios.tcgetattr(0) if use_in else None
    if inter:
        signal.signal(signal.SIGWINCH, lambda *_: send(b'\x1dW%d;%d\n' % size()))
    t0, hold, held = time.time(), inter and a.wait, b''
    end, rc, buf, inesc, why, lost = time.time() + a.timeout, None, b'', False, '', False
    try:
        if use_in: tty.setraw(0)
        while rc is None:
            r, _, _ = select.select([fd] + ([0] if inter else []), [], [], .2 if held else 1)
            if fd in r:
                try: d = os.read(fd, 65536)
                except BlockingIOError: d = None
                except OSError: d = b''
                if d == b'': why, rc, lost = 'USB 已断开(设备重启了)', 1, True; break
                out = bytearray()
                for c in d or b'':
                    if inesc:
                        if c == 10: inesc = False; rc = int(buf[1:] or 0) if buf[:1] == b'E' else rc
                        else: buf += bytes([c])
                    elif c == ESC: inesc, buf = True, b''
                    else: out.append(c)
                held += out
            if held and (not hold or time.time() > t0 + 1 or rc == 0):
                sys.stdout.buffer.write(held); sys.stdout.buffer.flush(); held = b''
            if 0 in r:
                k = os.read(0, 4096)
                i = k.find(b'\x1d')
                if i >= 0 or not k:
                    send(k[:max(i, 0)] + b'\x1dQ\n'); why, rc = '已退出', 0; break
                send(k)
            if not inter and time.time() > end:
                send(b'\x1dQ\n'); why, rc = '超时，已终止命令', 124
    finally:
        if old: termios.tcsetattr(0, termios.TCSADRAIN, old)
    if (inter or why) and not (hold and rc in (126, 127)): print('\r\n[%s]' % (why or '会话结束，退出码 %d' % rc), file=sys.stderr)
    return rc, lost

if __name__ == '__main__':
    try: sys.exit(main())
    except KeyboardInterrupt: sys.exit(130)
