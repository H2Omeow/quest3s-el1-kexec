#!/usr/bin/env python3
"""kswitch.py 里嵌的终端：一个小的 VT100/xterm 子集仿真器 + 画它的 Qt 控件。

Screen    只管字符网格：光标、换行、滚动区、擦除、颜色、备用屏幕。够 shell 和 top/vi 这类全屏程序用。
TermView  在伪终端里跑一条命令（kswitch 用它跑 `r73_term.py -w`），把输出喂给 Screen 并画出来，
          键盘输入原样送进去。滚轮翻看历史，Ctrl+Shift+V / 鼠标中键粘贴，Ctrl+Shift+C 复制全部输出。
"""
import codecs, collections, fcntl, math, os, pty, re, signal, struct, sys, termios, unicodedata
from PyQt5 import QtCore, QtGui, QtWidgets
from PyQt5.QtCore import Qt

DEF = (None, None, False, False)   # 前景、背景、加粗、反色


class Screen:
    def __init__(self, rows=24, cols=80, reply=None):
        self.rows, self.cols = rows, cols
        self.reply = reply or (lambda b: None)   # 程序查询光标位置等时的应答
        self.hist = collections.deque(maxlen=5000)
        self.dec = codecs.getincrementaldecoder('utf-8')('replace')
        self.reset()

    def reset(self):
        self.attr = DEF
        self.lines = [self.blank() for _ in range(self.rows)]
        self.cx = self.cy = 0
        self.wrap = False              # 写满最后一列后，下一个字符先换行
        self.top, self.bot = 0, self.rows - 1
        self.saved = (0, 0, DEF)
        self.alt = None                # 在备用屏幕时，这里存着主屏幕
        self.show_cursor = True
        self.appkeys = False           # 方向键用 ESC O x 还是 ESC [ x
        self.st, self.par = 0, ''

    def cell(self):
        return (' ', (None, self.attr[1], False, False))

    def blank(self):
        return [self.cell()] * self.cols

    # ---------- 输入 ----------
    RUN = re.compile(r'[\x20-\x7e]{2,}')

    def feed(self, data):
        text = self.dec.decode(data)
        pos, n = 0, len(text)
        while pos < n:
            if self.st == 0:            # 成段的普通字符一次写完（大量输出时快得多）
                m = self.RUN.match(text, pos)
                if m:
                    self.put_run(m.group())
                    pos = m.end()
                    continue
            self.feed1(text[pos])
            pos += 1

    def put_run(self, run):
        a = self.attr
        while run:
            if self.wrap:
                self.cx, self.wrap = 0, False
                self.lf()
            k = min(len(run), self.cols - self.cx)
            self.lines[self.cy][self.cx:self.cx + k] = [(c, a) for c in run[:k]]
            self.cx += k
            if self.cx >= self.cols: self.cx, self.wrap = self.cols - 1, True
            run = run[k:]

    def feed1(self, ch):
        if True:
            st = self.st
            if st == 0:
                o = ord(ch)
                if o >= 32:
                    if o != 127: self.put(ch)
                elif ch == '\x1b': self.st = 1
                elif ch in '\n\x0b\x0c': self.lf()
                elif ch == '\r': self.cx, self.wrap = 0, False
                elif ch == '\b':
                    if self.cx > 0: self.cx -= 1
                    self.wrap = False
                elif ch == '\t':
                    self.cx = min(self.cols - 1, (self.cx // 8 + 1) * 8)
            elif st == 1:
                self.st = 0
                if ch == '[': self.st, self.par = 2, ''
                elif ch in ']P^_': self.st = 3
                elif ch in '()*+#%': self.st = 5
                elif ch == '7': self.saved = (self.cx, self.cy, self.attr)
                elif ch == '8': self.cx, self.cy, self.attr = self.saved; self.clamp()
                elif ch == 'M':
                    if self.cy == self.top: self.scroll_down(1)
                    elif self.cy > 0: self.cy -= 1
                elif ch == 'D': self.lf()
                elif ch == 'E': self.cx = 0; self.lf()
                elif ch == 'c': self.reset()
            elif st == 2:
                if ' ' <= ch <= '?': self.par += ch
                elif '@' <= ch <= '~': self.st = 0; self.csi(ch)
                elif ch == '\x1b': self.st = 1
                elif ch == '\r': self.cx = 0
                elif ch == '\n': self.lf()
            elif st == 3:                 # OSC 等：丢到结束符为止
                if ch == '\a': self.st = 0
                elif ch == '\x1b': self.st = 4
            else:                         # 4: 字符串结束符的第二个字节；5: 字符集选择的那个字节
                self.st = 0

    def put(self, ch):
        if unicodedata.combining(ch) or ch in '​‌‍︎️': return
        w = 2 if unicodedata.east_asian_width(ch) in 'WF' else 1
        if w > self.cols: return
        if self.wrap or self.cx + w > self.cols:
            self.cx, self.wrap = 0, False
            self.lf()
        line = self.lines[self.cy]
        line[self.cx] = (ch, self.attr)
        if w == 2: line[self.cx + 1] = ('', self.attr)
        self.cx += w
        if self.cx >= self.cols: self.cx, self.wrap = self.cols - 1, True

    def lf(self):
        if self.cy == self.bot: self.scroll_up(1)
        elif self.cy < self.rows - 1: self.cy += 1

    def scroll_up(self, n):
        for _ in range(min(n, self.rows)):
            line = self.lines.pop(self.top)
            if self.top == 0 and self.alt is None: self.hist.append(line)
            self.lines.insert(self.bot, self.blank())

    def scroll_down(self, n):
        for _ in range(min(n, self.rows)):
            self.lines.pop(self.bot)
            self.lines.insert(self.top, self.blank())

    def clamp(self):
        self.cx = max(0, min(self.cols - 1, self.cx))
        self.cy = max(0, min(self.rows - 1, self.cy))
        self.wrap = False

    def erase(self, y, x0, x1):
        line, c = self.lines[y], self.cell()
        for x in range(max(0, x0), min(self.cols, x1)): line[x] = c

    def csi(self, fin):
        p = self.par
        priv = p[:1] if p[:1] in '?>=<' else ''
        if priv: p = p[1:]
        if any(c < '0' for c in p): return     # 带中间字节的序列（光标形状之类）不处理
        nums = [int(x) if x.isdigit() else 0 for x in re.split('[;:]', p)] if p else []
        n = lambda i=0, d=1: nums[i] if i < len(nums) and nums[i] else d
        if fin == 'm':
            if not priv: self.sgr(nums or [0])
            return
        if fin in 'hl':
            on = fin == 'h'
            for v in nums:
                if priv == '?' and v in (47, 1047, 1049):
                    if on and self.alt is None:
                        self.alt = (self.lines, self.cx, self.cy)
                        self.lines = [self.blank() for _ in range(self.rows)]
                    elif not on and self.alt is not None:
                        self.lines, self.cx, self.cy = self.alt
                        self.alt = None
                        self.top, self.bot = 0, self.rows - 1
                        self.clamp()
                elif priv == '?' and v == 25: self.show_cursor = on
                elif priv == '?' and v == 1: self.appkeys = on
            return
        if priv: return
        if fin == 'A': self.cy = max(self.top if self.cy >= self.top else 0, self.cy - n()); self.wrap = False
        elif fin in 'Be': self.cy = min(self.bot if self.cy <= self.bot else self.rows - 1, self.cy + n()); self.wrap = False
        elif fin in 'Ca': self.cx = min(self.cols - 1, self.cx + n()); self.wrap = False
        elif fin == 'D': self.cx = max(0, self.cx - n()); self.wrap = False
        elif fin == 'E': self.cy, self.cx = min(self.rows - 1, self.cy + n()), 0; self.wrap = False
        elif fin == 'F': self.cy, self.cx = max(0, self.cy - n()), 0; self.wrap = False
        elif fin in 'G`': self.cx = n() - 1; self.clamp()
        elif fin == 'd': self.cy = n() - 1; self.clamp()
        elif fin in 'Hf': self.cy, self.cx = n(0) - 1, n(1) - 1; self.clamp()
        elif fin == 'J':
            m = n(0, 0)
            if m == 0:
                self.erase(self.cy, self.cx, self.cols)
                for y in range(self.cy + 1, self.rows): self.erase(y, 0, self.cols)
            elif m == 1:
                for y in range(self.cy): self.erase(y, 0, self.cols)
                self.erase(self.cy, 0, self.cx + 1)
            else:
                for y in range(self.rows): self.erase(y, 0, self.cols)
        elif fin == 'K':
            m = n(0, 0)
            if m == 0: self.erase(self.cy, self.cx, self.cols)
            elif m == 1: self.erase(self.cy, 0, self.cx + 1)
            else: self.erase(self.cy, 0, self.cols)
        elif fin == 'X': self.erase(self.cy, self.cx, self.cx + n())
        elif fin == 'P':
            line, k = self.lines[self.cy], min(n(), self.cols - self.cx)
            del line[self.cx:self.cx + k]
            line.extend([self.cell()] * k)
        elif fin == '@':
            line, k = self.lines[self.cy], min(n(), self.cols - self.cx)
            line[self.cx:self.cx] = [self.cell()] * k
            del line[self.cols:]
        elif fin == 'L' and self.top <= self.cy <= self.bot:
            for _ in range(min(n(), self.bot - self.cy + 1)):
                self.lines.pop(self.bot)
                self.lines.insert(self.cy, self.blank())
        elif fin == 'M' and self.top <= self.cy <= self.bot:
            for _ in range(min(n(), self.bot - self.cy + 1)):
                self.lines.pop(self.cy)
                self.lines.insert(self.bot, self.blank())
        elif fin == 'S': self.scroll_up(n())
        elif fin == 'T': self.scroll_down(n())
        elif fin == 'r':
            t, b = n(0) - 1, n(1, self.rows) - 1
            if 0 <= t < b < self.rows: self.top, self.bot = t, b
            else: self.top, self.bot = 0, self.rows - 1
            self.cx = self.cy = 0; self.wrap = False
        elif fin == 's': self.saved = (self.cx, self.cy, self.attr)
        elif fin == 'u': self.cx, self.cy, self.attr = self.saved; self.clamp()
        elif fin == 'n' and n(0, 0) == 6: self.reply(b'\x1b[%d;%dR' % (self.cy + 1, self.cx + 1))
        elif fin == 'c': self.reply(b'\x1b[?1;2c')

    def sgr(self, nums):
        fg, bg, bold, rev = self.attr
        i = 0
        while i < len(nums):
            v = nums[i]
            if v == 0: fg, bg, bold, rev = DEF
            elif v == 1: bold = True
            elif v == 22: bold = False
            elif v == 7: rev = True
            elif v == 27: rev = False
            elif 30 <= v <= 37: fg = v - 30
            elif v == 39: fg = None
            elif 40 <= v <= 47: bg = v - 40
            elif v == 49: bg = None
            elif 90 <= v <= 97: fg = v - 82
            elif 100 <= v <= 107: bg = v - 92
            elif v in (38, 48):
                col = None
                if i + 2 < len(nums) and nums[i + 1] == 5: col, i = nums[i + 2], i + 2
                elif i + 4 < len(nums) and nums[i + 1] == 2: col, i = tuple(nums[i + 2:i + 5]), i + 4
                else: i = len(nums)
                if col is not None:
                    if v == 38: fg = col
                    else: bg = col
            i += 1
        self.attr = (fg, bg, bold, rev)

    # ---------- 尺寸、导出 ----------
    def resize(self, rows, cols):
        if (rows, cols) == (self.rows, self.cols): return
        pad = (' ', DEF)
        fit = lambda l: l[:cols] + [pad] * (cols - len(l))
        self.lines = [fit(l) for l in self.lines]
        if self.alt: self.alt = ([fit(l) for l in self.alt[0]][:rows] + [[pad] * cols for _ in range(rows - len(self.alt[0]))], self.alt[1], self.alt[2])
        while len(self.lines) > rows:
            if self.cy < len(self.lines) - 1 and not any(c[0].strip() for c in self.lines[-1]):
                self.lines.pop()
            else:
                line = self.lines.pop(0)
                if self.alt is None: self.hist.append(line)
                self.cy = max(0, self.cy - 1)
        while len(self.lines) < rows: self.lines.append([pad] * cols)
        self.rows, self.cols = rows, cols
        self.top, self.bot = 0, rows - 1
        self.clamp()

    def text(self):
        out = [''.join(c[0] for c in l).rstrip() for l in list(self.hist) + self.lines]
        while out and not out[-1]: out.pop()
        return '\n'.join(out)


# 16 色（配深色背景），后面是算出来的 256 色
PAL = ['#2a3040', '#f87171', '#4ade80', '#f5c56b', '#60a5fa', '#c084fc', '#22d3ee', '#c9cfdd',
       '#596177', '#fca5a5', '#86efac', '#fde68a', '#93c5fd', '#d8b4fe', '#67e8f9', '#f4f6fa']
BG, FG = '#0b0e13', '#c9cfdd'
KEYS = {Qt.Key_Up: b'A', Qt.Key_Down: b'B', Qt.Key_Right: b'C', Qt.Key_Left: b'D', Qt.Key_Home: b'H', Qt.Key_End: b'F'}
KEYS2 = {Qt.Key_PageUp: b'\x1b[5~', Qt.Key_PageDown: b'\x1b[6~', Qt.Key_Delete: b'\x1b[3~', Qt.Key_Insert: b'\x1b[2~',
         Qt.Key_Escape: b'\x1b', Qt.Key_Tab: b'\t', Qt.Key_Backtab: b'\x1b[Z', Qt.Key_Backspace: b'\x7f',
         Qt.Key_Return: b'\r', Qt.Key_Enter: b'\r',
         Qt.Key_F1: b'\x1bOP', Qt.Key_F2: b'\x1bOQ', Qt.Key_F3: b'\x1bOR', Qt.Key_F4: b'\x1bOS', Qt.Key_F5: b'\x1b[15~',
         Qt.Key_F6: b'\x1b[17~', Qt.Key_F7: b'\x1b[18~', Qt.Key_F8: b'\x1b[19~', Qt.Key_F9: b'\x1b[20~', Qt.Key_F10: b'\x1b[21~'}


def color(c, default):
    if c is None: return default
    if isinstance(c, tuple): return '#%02x%02x%02x' % tuple(max(0, min(255, v)) for v in c)
    if c < 16: return PAL[c]
    if c < 232:
        c -= 16
        f = lambda v: 0 if v == 0 else 55 + 40 * v
        return '#%02x%02x%02x' % (f(c // 36), f(c // 6 % 6), f(c % 6))
    v = 8 + 10 * (min(c, 255) - 232)
    return '#%02x%02x%02x' % (v, v, v)


class TermView(QtWidgets.QWidget):
    PAD = 6
    ended = QtCore.pyqtSignal()     # 里面的程序退出了

    def __init__(self, argv, cwd, block=b'\x1d', bye=b'\x1d'):
        super().__init__()
        self.argv, self.cwd = argv, cwd
        self.block = block          # 不送进去的字节（r73_term.py 用 Ctrl-] 退出，误按会断开）
        self.bye = bye              # 关闭时先送这个，让里面的程序自己正常退出（r73_term.py 会通知设备端结束会话）
        self.setFocusPolicy(Qt.StrongFocus)
        self.setCursor(Qt.IBeamCursor)
        f = QtGui.QFont('DejaVu Sans Mono')
        f.setStyleHint(QtGui.QFont.Monospace)
        f.setPointSize(9)
        self.f_norm, self.f_bold = f, QtGui.QFont(f)
        self.f_bold.setBold(True)
        fm = QtGui.QFontMetricsF(f)
        self.cw, self.lh, self.asc = fm.horizontalAdvance('M'), math.ceil(fm.height()), fm.ascent()
        self.scr = Screen(24, 80, self.send)
        self.fd = self.pid = self.note = None
        self.off = 0                # 往回翻了多少行
        self.setMinimumSize(int(self.cw * 40), self.lh * 6)

    def running(self):
        return self.fd is not None

    def start(self):
        self.stop()
        pid, fd = pty.fork()
        if pid == 0:
            try:
                os.chdir(self.cwd)
                os.environ['TERM'] = 'xterm-256color'
                os.execv(self.argv[0], self.argv)
            finally:
                os._exit(127)
        self.pid, self.fd = pid, fd
        self.winsize()
        self.note = QtCore.QSocketNotifier(fd, QtCore.QSocketNotifier.Read, self)
        self.note.activated.connect(self.on_read)

    def stop(self):
        if self.fd is None: return
        self.note.setEnabled(False)
        self.note.deleteLater()
        self.note = None
        try:
            if self.bye:
                os.write(self.fd, self.bye)
                for _ in range(20):
                    if os.waitpid(self.pid, os.WNOHANG)[0]: break
                    QtCore.QThread.msleep(25)
        except OSError: pass
        try: os.kill(self.pid, signal.SIGHUP)
        except OSError: pass
        try: os.close(self.fd)
        except OSError: pass
        try:
            for _ in range(20):
                if os.waitpid(self.pid, os.WNOHANG)[0]: break
                QtCore.QThread.msleep(25)
            else:
                os.kill(self.pid, signal.SIGKILL)
                os.waitpid(self.pid, 0)
        except OSError: pass
        self.fd = self.pid = None

    def on_read(self):
        try: d = os.read(self.fd, 65536)
        except OSError: d = b''
        if not d:
            self.stop()
            self.say('终端已断开')
            self.ended.emit()
            return
        self.scr.feed(d)
        self.update()

    def say(self, text):
        """在终端里插一行提示（不经过里面的程序）"""
        self.scr.feed(('\r\n\x1b[0;33m[%s]\x1b[0m\r\n' % text).encode())
        self.update()

    def send(self, b):
        if self.fd is None: return
        for c in self.block: b = b.replace(bytes([c]), b'')
        try:
            while b: b = b[os.write(self.fd, b):]
        except OSError: pass

    def winsize(self):
        if self.fd is None: return
        try: fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack('HHHH', self.scr.rows, self.scr.cols, 0, 0))
        except OSError: pass

    def paste(self):
        t = QtWidgets.QApplication.clipboard().text()
        if t: self.off = 0; self.send(t.replace('\r\n', '\r').replace('\n', '\r').encode())

    def copy_all(self):
        QtWidgets.QApplication.clipboard().setText(self.scr.text())

    # ---------- 事件 ----------
    def event(self, e):
        if e.type() == QtCore.QEvent.KeyPress and e.key() in (Qt.Key_Tab, Qt.Key_Backtab):
            self.keyPressEvent(e)
            return True
        return super().event(e)

    def keyPressEvent(self, e):
        k, mod, txt = e.key(), e.modifiers(), e.text()
        if mod & Qt.ControlModifier and mod & Qt.ShiftModifier:
            if k == Qt.Key_V: self.paste()
            elif k == Qt.Key_C: self.copy_all()
            return
        if mod & Qt.ShiftModifier and k in (Qt.Key_PageUp, Qt.Key_PageDown):
            self.scroll(self.scr.rows - 1 if k == Qt.Key_PageUp else 1 - self.scr.rows)
            return
        if k in KEYS: b = (b'\x1bO' if self.scr.appkeys else b'\x1b[') + KEYS[k]
        elif k in KEYS2: b = KEYS2[k]
        elif txt: b = txt.encode('utf-8')
        else: return
        if mod & Qt.AltModifier and txt and k not in KEYS2: b = b'\x1b' + b
        self.off = 0
        self.send(b)
        self.update()

    def scroll(self, d):
        self.off = max(0, min(len(self.scr.hist), self.off + d))
        self.update()

    def wheelEvent(self, e):
        self.scroll(3 if e.angleDelta().y() > 0 else -3)

    def mousePressEvent(self, e):
        self.setFocus()
        if e.button() == Qt.MiddleButton: self.paste()

    def focusInEvent(self, e): self.update()
    def focusOutEvent(self, e): self.update()

    def resizeEvent(self, e):
        cols = max(20, int((self.width() - 2 * self.PAD) / self.cw))
        rows = max(4, int((self.height() - 2 * self.PAD) / self.lh))
        self.scr.resize(rows, cols)
        self.winsize()

    def paintEvent(self, e):
        s, P, cw, lh = self.scr, self.PAD, self.cw, self.lh
        p = QtGui.QPainter(self)
        p.setRenderHint(QtGui.QPainter.TextAntialiasing)
        path = QtGui.QPainterPath()
        path.addRoundedRect(QtCore.QRectF(self.rect()).adjusted(.5, .5, -.5, -.5), 10, 10)
        p.fillPath(path, QtGui.QColor(BG))
        p.setPen(QtGui.QColor('#3b82f6' if self.hasFocus() else '#222838'))
        p.drawPath(path)
        view = s.lines
        if self.off:
            h = list(s.hist)
            view = (h[len(h) - self.off:] + s.lines)[:s.rows]
        bold = None
        for y, line in enumerate(view):
            py = P + y * lh
            for x, (c, a) in enumerate(line):
                if x >= s.cols: break
                fg, bg, b, rev = a
                if rev: fg, bg = (bg if bg is not None else -1), (fg if fg is not None else -2)
                if bg is not None:
                    w = 2 if c and unicodedata.east_asian_width(c) in 'WF' else 1
                    p.fillRect(QtCore.QRectF(P + x * cw, py, cw * w, lh), QtGui.QColor(FG if bg == -2 else color(bg, BG)))
                if c and c != ' ':
                    if b != bold:
                        bold = b
                        p.setFont(self.f_bold if b else self.f_norm)
                    p.setPen(QtGui.QColor(BG if fg == -1 else color(fg, FG)))
                    p.drawText(QtCore.QPointF(P + x * cw, py + self.asc), c)
        if not self.off and s.show_cursor and self.fd is not None:
            r = QtCore.QRectF(P + s.cx * cw, P + s.cy * lh, cw, lh)
            if self.hasFocus():
                p.fillRect(r, QtGui.QColor('#c9cfdd'))
                c = s.lines[s.cy][s.cx][0]
                if c and c != ' ':
                    p.setFont(self.f_norm)
                    p.setPen(QtGui.QColor(BG))
                    p.drawText(QtCore.QPointF(r.x(), r.y() + self.asc), c)
            else:
                p.setPen(QtGui.QColor('#6b7388'))
                p.drawRect(r.adjusted(.5, .5, -.5, -.5))
        if self.off:
            p.setFont(self.f_norm)
            p.setPen(QtGui.QColor('#f5c56b'))
            t = '↑ 往回翻了 %d 行，按任意键回到底部' % self.off
            p.drawText(QtCore.QRectF(0, 2, self.width() - 10, lh), Qt.AlignRight, t)


if __name__ == '__main__':   # 单独运行：在这个控件里开一个本机 shell，用来试仿真器
    app = QtWidgets.QApplication(sys.argv)
    w = TermView(['/bin/bash', '--norc', '-i'], os.getcwd(), b'', b'')
    w.resize(760, 440)
    w.ended.connect(app.quit)
    w.show()
    w.start()
    sys.exit(app.exec_())
