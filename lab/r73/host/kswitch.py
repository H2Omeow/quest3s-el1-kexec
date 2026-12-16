#!/usr/bin/env python3
"""Quest 3S 内核切换（图形界面，PyQt5）。  运行: python3 kswitch.py

两步分开，由使用者自己点：
  1. 获取 root   —— 原厂系统下运行 root 工具（输出一律丢弃，只用 `adb shell id -u` 判断成没成功）
  2. 切换到 R73  —— 调用本目录的 boot_r73.sh（它再调 run_handoff.sh 完成交接）
另有：回到原厂系统、重启头显、打开 Wi-Fi，以及进入 R73 之后启动 Arch 容器 / VR 桌面。
右下角“R73 终端”标签页是嵌在窗口里的 R73 root 终端（kterm.py 画的，里面跑 `r73_term.py -w`）。

切换任务是脱离本窗口在后台运行的（它要一直守到头显回到原厂系统，好恢复 Wi-Fi 等设置），
关掉窗口不会中止它；再次打开窗口会接着显示它的进度。界面上不显示设备序列号。
"""
import fcntl, glob, os, queue, re, signal, subprocess, sys, threading, time
from PyQt5 import QtCore, QtGui, QtWidgets
from PyQt5.QtCore import Qt
from kterm import TermView

W = os.path.dirname(os.path.realpath(__file__))
ROOT_TOOL = os.path.join(os.path.dirname(W), 'root_tool')
# 下拉框里列出的镜像；也可以手动输入别的标签（对应本目录的 initrd.cpio.gz.<标签>）
IMAGES = [('r73z83', '现用：Arch 桌面和 VR 桌面都在它上面验证过'),
          ('r73z77', '较早的稳妥版本'),
          ('r73k4', '重新编译的内核，上机次数少')]
MINBAT = 15      # next_run.sh 给 run_handoff.sh 的下限，低于它交接脚本会自己中止
HOLD = 43200     # 切换任务最多守 12 小时，等头显回到原厂系统
AUTO_DESK = False  # released 版：默认不自动起 Arch/VR 桌面（那套是另一项实验，见 RELEASE.md）
DEVNULL = subprocess.DEVNULL


def run(cmd, timeout, env=None):
    """运行一条命令，返回 (退出码, 输出)。超时或启动失败返回 (-1, '')。"""
    try:
        p = subprocess.run(cmd, stdin=DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=timeout, env=env, cwd=W)
        return p.returncode, p.stdout.decode('utf-8', 'replace').replace('\r', '')
    except (subprocess.TimeoutExpired, OSError):
        return -1, ''


def adb_env(ser):
    return dict(os.environ, ANDROID_SERIAL=ser)


def adb_sh(ser, cmd, timeout=8):
    rc, out = run(['adb', 'shell', cmd], timeout, adb_env(ser))
    return out.strip() if rc == 0 else ''


def r73_ports():
    """R73 运行时它的 USB 串口：{接口号: 设备节点}"""
    out = {}
    for d in glob.glob('/sys/class/tty/ttyACM*'):
        iface = os.path.realpath(d + '/device')
        try:
            rd = lambda p: open(p).read().strip().lower()
            if rd(iface + '/../idVendor') == '2833' and rd(iface + '/../idProduct') == '5013':
                out[int(rd(iface + '/bInterfaceNumber'), 16)] = '/dev/' + os.path.basename(d)
        except (OSError, ValueError):
            pass
    return out


def pgrep(pattern):
    """命令行匹配 pattern 的进程。`sh -c "……"` 这种外壳不算：它的命令行里可能只是碰巧带着这些字样。"""
    rc, out = run(['pgrep', '-af', pattern], 5)
    me = str(os.getpid())
    return [l for l in out.splitlines() if l.strip() and not l.startswith(me + ' ')
            and not re.match(r'\d+ \S*sh -\w*c ', l) and 'pgrep' not in l]


def root_tool_running():
    """root 工具是否正在执行。只认“用 shell 执行 root_tool”和它拉起的程序，编辑器里打开那个文件不算。"""
    for l in pgrep(r'root_tool|fuguquest'):
        if re.match(r'\d+ (?:\S*/)?(?:ba|da)?sh (?:\S*/)?root_tool(?: |$)', l) or re.match(r'\d+ \S*fuguquest', l):
            return True
    return False


def runner():
    """正在运行的切换任务的镜像标签；没有则 None"""
    for l in pgrep(r'boot_r73\.sh|run_handoff\.sh|run_z\.sh'):
        m = re.match(r'\d+ (?:\S*sh )?\S*(?:boot_r73|run_z)\.sh (\S+)', l)
        if m: return m.group(1)
        m = re.match(r'\d+ (?:\S*sh )?\S*run_handoff\.sh \S+ (\S+?)(-1)?$', l)
        if m: return m.group(1)
    return None


def probe(light):
    """看头显现在处于什么状态。light=True 时只做最少的查询（交接过程中不打扰头显）。"""
    st = {'mode': 'none', 'runner': runner(), 'ser': None}
    if r73_ports():
        st['mode'] = 'r73'
        return st
    rc, out = run(['adb', 'devices', '-l'], 6)
    lines = [l for l in out.splitlines()[1:] if l.strip()]
    quests = [l.split() for l in lines if 'model:Quest_3S' in l]
    if not quests:
        if any('unauthorized' in l for l in lines): st['mode'] = 'unauth'
        return st
    if len(quests) > 1:
        st['mode'] = 'multi'
        return st
    st['ser'] = ser = quests[0][0]
    if quests[0][1] != 'device':
        st['mode'] = 'unauth'
        return st
    st['mode'] = 'stock'
    q = 'echo U=$(id -u); echo K=$(uname -r); echo BC=$(getprop sys.boot_completed); echo UP=$(cut -d. -f1 /proc/uptime)'
    if not light:
        q += '; echo WF=$(settings get global wifi_on); dumpsys battery | grep -E "^ *(level|status):"'
    out = adb_sh(ser, q, 10)
    for k, v in re.findall(r'^(\w+)=(.*)$', out, re.M): st[k] = v.strip()
    m = re.search(r'level: *(\d+)', out)
    if m: st['bat'] = int(m.group(1))
    m = re.search(r'status: *(\d+)', out)
    if m: st['chg'] = {'2': '充电中', '5': '已充满', '3': '放电中', '4': '未充电'}.get(m.group(1), '')
    return st


# run_handoff.sh 的输出里只挑这些行显示（其余的是给排查用的细节）
def tr_run(line):
    m = re.search(r'BATTERY_LOW (\d+)%', line)
    if m: return 'err', '电量 %s%% 太低，交接脚本已中止。先充电。' % m.group(1)
    if 'BATTERY_UNKNOWN' in line: return 'err', '读不到电量，交接脚本已中止。'
    m = re.match(r'battery: (\d+)%', line)
    if m: return 'info', '电量 %s%%' % m.group(1)
    m = re.match(r'dev=(\w*) src=(\w+)', line)
    if m: return ('info', '镜像已传到头显，校验一致') if m.group(1) == m.group(2) else ('err', '镜像传到头显后校验不一致')
    if 'SHA MISMATCH' in line: return 'err', '校验不一致，交接脚本已中止。'
    if 'NO KERNEL' in line: return 'err', '缺这个镜像配套的内核文件（kimg 目录），已中止。'
    if 'root FAIL' in line: return 'err', '头显上没有 root 权限，交接脚本已中止。'
    if re.search(r'NO_DEVICE|NO_QUEST', line): return 'err', '没找到头显，已中止。'
    if line.startswith('radios:'): return 'info', '已关闭头显的 Wi-Fi 和蓝牙（回到原厂系统后恢复）'
    if line.startswith('sleepdisp:'): return 'info', '头显屏幕已休眠'
    if re.search(r'READY|loaded=1', line): return 'info', '新内核已装载，准备交接'
    if line.startswith('exec@'): return 'ok', '已交接：头显正在进入 R73，大约 1–2 分钟后安卓启动'
    m = re.match(r'RECOVERED \+(\d+)s', line)
    if m: return 'ok', '头显已回到原厂系统（这次 R73 运行了约 %d 分钟）' % (int(m.group(1)) // 60)
    if line.startswith('GAVE_UP'): return 'err', '等了太久，不再等头显回到原厂系统。'
    m = re.match(r'radios restored: wifi=(\S+)', line)
    if m: return 'info', 'Wi-Fi 已恢复为切换前的状态（现在%s）' % ('开' if m.group(1) == '1' else '关')
    if line.startswith('=== DONE'): return 'info', '切换任务结束。'
    return None


def tr_boot(line):
    if re.search(r' try \d+', line): return 'info', '切换任务开始'
    if 'ANDROID UP' in line: return 'ok', 'R73 上的安卓已启动，可以戴上头显了。'
    if 'died early' in line: return 'err', 'R73 没能把安卓启动起来，头显会自动回到原厂系统。'
    if 'tries failed' in line: return 'err', '这次切换没成功。回到原厂系统后需要重新获取 root 再切换。'
    return None


QSS = """
QWidget#win { background: #0f1218; }
QLabel { color: #d7dbe6; background: transparent; }
QFrame#card { background: #181c26; border: 1px solid #262c3a; border-radius: 14px; }
QFrame#hero { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #1c2233, stop:1 #171b26);
              border: 1px solid #2b3246; border-radius: 16px; }
QLabel#h1 { font-size: 22px; font-weight: 700; color: #f4f6fa; }
QLabel#sub { color: #8891a5; font-size: 12px; }
QLabel#mode { font-size: 21px; font-weight: 700; }
QLabel#cardTitle { font-size: 15px; font-weight: 700; color: #eef1f6; }
QLabel#hint { color: #8891a5; font-size: 12px; }
QLabel#note { color: #aab2c5; font-size: 12px; }
QLabel#chip { background: #232a3b; border: 1px solid #2f3750; border-radius: 11px; padding: 3px 11px;
              color: #c9cfdd; font-size: 12px; }
QLabel#chip[tone="good"] { background: #14301f; border-color: #1f5a37; color: #7ee2a8; }
QLabel#chip[tone="warn"] { background: #33280f; border-color: #5c4718; color: #f5c56b; }
QLabel#step { min-width: 36px; max-width: 36px; min-height: 36px; max-height: 36px; border-radius: 18px;
              background: #262d3f; color: #8891a5; font-size: 15px; font-weight: 700; }
QLabel#step[state="active"] { background: #3b82f6; color: white; }
QLabel#step[state="done"] { background: #1f9d55; color: white; }
QPushButton { background: #262d3f; color: #dfe3ec; border: 1px solid #343c52; border-radius: 9px;
              padding: 7px 15px; font-size: 13px; }
QPushButton:hover { background: #303a53; border-color: #445070; }
QPushButton:pressed { background: #222838; }
QPushButton:disabled { color: #596177; background: #1b202b; border-color: #242a38; }
QPushButton#primary { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #3b82f6, stop:1 #6366f1);
                      border: none; color: white; font-size: 14px; font-weight: 700; padding: 10px 24px; }
QPushButton#primary:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #5596fb, stop:1 #7c7ff5); }
QPushButton#primary:pressed { background: #3567c9; }
QPushButton#primary:disabled { background: #222838; color: #596177; }
QPushButton#back { background: #2b2230; border-color: #4a3350; color: #e9c3f0; font-size: 14px; padding: 10px 20px; }
QPushButton#back:hover { background: #38293f; }
QPushButton#back:disabled { color: #596177; background: #1b202b; border-color: #242a38; }
QComboBox { background: #10141c; color: #e6e9f0; border: 1px solid #343c52; border-radius: 8px;
            padding: 5px 10px; min-width: 110px; font-size: 13px; }
QComboBox::drop-down { border: none; width: 22px; }
QComboBox QAbstractItemView { background: #181c26; color: #e6e9f0; border: 1px solid #343c52;
                              selection-background-color: #3b82f6; outline: none; }
QTextEdit#log { background: #0b0e13; border: 1px solid #222838; border-radius: 10px; color: #c9cfdd;
                padding: 6px; font-size: 12px; }
QPushButton#tab { background: transparent; border: none; border-radius: 8px; color: #8891a5;
                  font-size: 14px; font-weight: 700; padding: 6px 14px; }
QPushButton#tab:hover { color: #d7dbe6; }
QPushButton#tab[hot="true"] { color: #4ade80; }
QPushButton#tab:checked { background: #262d3f; color: #f4f6fa; }
QPushButton#mini { padding: 4px 10px; font-size: 12px; border-radius: 7px; }
QProgressBar { background: #232a3b; border: none; border-radius: 3px; max-height: 6px; min-height: 6px; }
QProgressBar::chunk { background: #3b82f6; border-radius: 3px; }
QProgressBar#busy::chunk { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #3b82f6, stop:1 #a78bfa); }
QScrollBar:vertical { background: transparent; width: 9px; margin: 2px; }
QScrollBar::handle:vertical { background: #333b50; border-radius: 4px; min-height: 24px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QMessageBox { background: #181c26; }
QMessageBox QLabel { color: #e6e9f0; font-size: 13px; }
"""
LOGCOL = {'ok': '#4ade80', 'err': '#f87171', 'info': '#d7dbe6', 'dim': '#6b7388'}


def confirm(parent, title, text):
    box = QtWidgets.QMessageBox(parent)
    box.setWindowTitle(title); box.setText(text); box.setIcon(QtWidgets.QMessageBox.Question)
    ok = box.addButton('确定', QtWidgets.QMessageBox.AcceptRole)
    box.addButton('取消', QtWidgets.QMessageBox.RejectRole)
    box.exec_()
    return box.clickedButton() is ok


def notify(parent, title, text, error=False):
    box = QtWidgets.QMessageBox(parent)
    box.setWindowTitle(title); box.setText(text)
    box.setIcon(QtWidgets.QMessageBox.Warning if error else QtWidgets.QMessageBox.Information)
    box.addButton('知道了', QtWidgets.QMessageBox.AcceptRole)
    box.exec_()


def lab(text, name, wrap=False):
    l = QtWidgets.QLabel(text)
    l.setObjectName(name)
    l.setWordWrap(wrap)
    return l


def restyle(w, **props):
    for k, v in props.items(): w.setProperty(k, v)
    w.style().unpolish(w); w.style().polish(w)


class App(QtWidgets.QWidget):
    def __init__(self):
        super().__init__()
        self.setObjectName('win')
        self.setWindowTitle('Quest 3S 内核切换')
        self.q = queue.Queue()
        self.st = {'mode': 'none', 'runner': None}
        self.busy = None          # 正在执行的动作的名字
        self.r73 = {}             # R73 下查到的信息
        self.r73_try = 0          # 下次去查 R73 信息的时间
        self.tag = None           # 正在跟踪进度的镜像标签
        self.offs = {}            # 进度文件读到哪了
        self.tail_until = 0
        self.root_fail = 0
        self.auto_at = 0          # 什么时候看到“安卓已启动”的；非 0 表示还欠一次自动启动桌面
        self.build()
        self.update_ui()
        threading.Thread(target=self.poll_loop, daemon=True).start()
        self.timer = QtCore.QTimer(self)
        self.timer.timeout.connect(self.drain)
        self.timer.start(200)

    # ---------- 界面 ----------
    def card(self, name='card'):
        f = QtWidgets.QFrame()
        f.setObjectName(name)
        sh = QtWidgets.QGraphicsDropShadowEffect(f)
        sh.setBlurRadius(28); sh.setOffset(0, 6); sh.setColor(QtGui.QColor(0, 0, 0, 90))
        f.setGraphicsEffect(sh)
        return f

    def step_card(self, num, title, hint):
        """带步骤圆点的卡片，返回 (卡片, 圆点, 放控件的竖排布局)"""
        f = self.card()
        h = QtWidgets.QHBoxLayout(f)
        h.setContentsMargins(16, 13, 16, 14); h.setSpacing(13)
        dot = lab(num, 'step')
        dot.setAlignment(Qt.AlignCenter)
        h.addWidget(dot, 0, Qt.AlignTop)
        v = QtWidgets.QVBoxLayout()
        v.setSpacing(7)
        v.addWidget(lab(title, 'cardTitle'))
        v.addWidget(lab(hint, 'hint', True))
        h.addLayout(v, 1)
        return f, dot, v

    def btn(self, text, cb, name=None):
        b = QtWidgets.QPushButton(text)
        if name: b.setObjectName(name)
        b.setCursor(Qt.PointingHandCursor)
        b.clicked.connect(cb)
        return b

    def build(self):
        outer = QtWidgets.QVBoxLayout(self)
        outer.setContentsMargins(20, 14, 20, 18); outer.setSpacing(12)

        head = QtWidgets.QHBoxLayout()
        head.addWidget(lab('Quest 3S 内核切换', 'h1'))
        head.addSpacing(12)
        head.addWidget(lab('原厂系统  ⇄  R73 内核 · 获取 root 和切换分两步，各自由你来点', 'sub'), 1, Qt.AlignBottom)
        self.b_fresh = self.btn('刷新状态', self.refresh)
        head.addWidget(self.b_fresh, 0, Qt.AlignVCenter)
        outer.addLayout(head)
        cols = QtWidgets.QHBoxLayout(); cols.setSpacing(14)
        outer.addLayout(cols, 1)
        m = QtWidgets.QVBoxLayout(); m.setSpacing(12)      # 左栏：状态和两个步骤
        right = QtWidgets.QVBoxLayout(); right.setSpacing(12)  # 右栏：R73 之后的操作和进度
        cols.addLayout(m, 11); cols.addLayout(right, 13)

        # 状态
        hero = self.card('hero')
        hv = QtWidgets.QVBoxLayout(hero)
        hv.setContentsMargins(18, 13, 18, 14); hv.setSpacing(8)
        row = QtWidgets.QHBoxLayout(); row.setSpacing(10)
        self.dot = QtWidgets.QLabel(); self.dot.setFixedSize(14, 14)
        row.addWidget(self.dot, 0, Qt.AlignVCenter)
        self.l_mode = lab('正在检查……', 'mode')
        row.addWidget(self.l_mode, 1)
        self.l_bat = lab('', 'note')
        row.addWidget(self.l_bat, 0, Qt.AlignVCenter)
        self.bar_bat = QtWidgets.QProgressBar(); self.bar_bat.setRange(0, 100); self.bar_bat.setTextVisible(False)
        self.bar_bat.setFixedWidth(120)
        row.addWidget(self.bar_bat, 0, Qt.AlignVCenter)
        hv.addLayout(row)
        self.chips = QtWidgets.QHBoxLayout(); self.chips.setSpacing(8)
        hv.addLayout(self.chips)
        self.l_info = lab('', 'note', True)
        hv.addWidget(self.l_info)
        self.l_task = lab('', 'note')
        hv.addWidget(self.l_task)
        self.bar_busy = QtWidgets.QProgressBar(); self.bar_busy.setObjectName('busy')
        self.bar_busy.setRange(0, 0); self.bar_busy.setTextVisible(False)
        hv.addWidget(self.bar_busy)
        m.addWidget(hero)

        # 第一步
        c, self.s1, v = self.step_card('1', '获取 root', '头显在原厂系统下时运行 root 工具。刚开机的头几分钟成功率低，没成功可以再点一次。')
        row = QtWidgets.QHBoxLayout(); row.setSpacing(8)
        self.b_root = self.btn('获取 root', lambda: self.start('获取 root', self.act_root), 'primary')
        self.b_reboot = self.btn('重启头显', lambda: self.start('重启头显', self.act_reboot, '重启头显？\n（取 root 连续失败时用；重启后 root 会失效，要重新获取）'))
        self.b_wifi = self.btn('打开 Wi-Fi', lambda: self.start('打开 Wi-Fi', self.act_wifi))
        self.l_root = lab('', 'hint')
        for w in (self.b_root, self.b_reboot, self.b_wifi): row.addWidget(w)
        row.addWidget(self.l_root, 1)
        v.addLayout(row)
        m.addWidget(c)

        # 第二步
        c, self.s2, v = self.step_card('2', '切换内核', '把头显交接给 R73 内核。切换时屏幕熄灭、USB 断开一两分钟，随后安卓在新内核上重新启动。')
        row = QtWidgets.QHBoxLayout(); row.setSpacing(8)
        row.addWidget(lab('镜像', 'note'))
        self.cb_tag = QtWidgets.QComboBox(); self.cb_tag.setEditable(True)
        self.cb_tag.addItems([t for t, _ in IMAGES])
        self.cb_tag.editTextChanged.connect(lambda *_: self.show_tag())
        row.addWidget(self.cb_tag)
        self.l_tag = lab('', 'hint')
        row.addWidget(self.l_tag, 1)
        v.addLayout(row)
        row = QtWidgets.QHBoxLayout(); row.setSpacing(8)
        self.b_switch = self.btn('切换到 R73', self.ask_switch, 'primary')
        self.b_stock = self.btn('回到原厂系统', lambda: self.start('回到原厂系统', self.act_stock, '让头显从 R73 重启回原厂系统？\nArch 容器里没保存的东西会丢。'), 'back')
        self.l_sw = lab('', 'hint')
        row.addWidget(self.b_switch); row.addWidget(self.b_stock); row.addWidget(self.l_sw, 1)
        v.addLayout(row)
        m.addWidget(c)
        m.addStretch(1)

        # R73 之后
        c, self.s3, v = self.step_card('＋', '进入 R73 之后', '切换成功后会自动启动 Arch 容器并把桌面接进 questvr；这几个按钮用于手动重来。')
        row = QtWidgets.QHBoxLayout(); row.setSpacing(8)
        self.b_arch = self.btn('启动 Arch 容器', lambda: self.start('启动 Arch 容器', self.act_arch))
        self.b_vr = self.btn('启动 VR 桌面', lambda: self.start('启动 VR 桌面', self.act_vr))
        self.b_vrstop = self.btn('停止 VR 桌面', lambda: self.start('停止 VR 桌面', self.act_vrstop))
        for w in (self.b_arch, self.b_vr, self.b_vrstop): row.addWidget(w)
        row.addStretch(1)
        v.addLayout(row)
        right.addWidget(c)

        # 进度 / R73 终端
        c = self.card()
        v = QtWidgets.QVBoxLayout(c)
        v.setContentsMargins(16, 12, 16, 14); v.setSpacing(8)
        row = QtWidgets.QHBoxLayout(); row.setSpacing(6)
        self.t_log = self.btn('进度', lambda: self.show_page(0), 'tab')
        self.t_term = self.btn('R73 终端', lambda: self.show_page(1), 'tab')
        for b in (self.t_log, self.t_term):
            b.setCheckable(True)
            row.addWidget(b)
        self.l_term = lab('', 'hint')
        row.addWidget(self.l_term, 1, Qt.AlignRight | Qt.AlignVCenter)
        self.b_paste = self.btn('粘贴', lambda: (self.term_w.paste(), self.term_w.setFocus()), 'mini')
        self.b_copy = self.btn('复制输出', self.term_copy, 'mini')
        self.b_recon = self.btn('重新连接', self.term_restart, 'mini')
        for b in (self.b_paste, self.b_copy, self.b_recon): row.addWidget(b)
        v.addLayout(row)
        self.pages = QtWidgets.QStackedWidget()
        self.log_w = QtWidgets.QTextEdit(); self.log_w.setObjectName('log'); self.log_w.setReadOnly(True)
        self.log_w.setMinimumHeight(90)
        self.pages.addWidget(self.log_w)
        self.term_cmd = [sys.executable, '-u', os.path.join(W, 'r73_term.py')]
        self.term_w = TermView(self.term_cmd, W)
        self.term_w.ended.connect(lambda: self.l_term.setText('终端已断开，点“重新连接”'))
        self.pages.addWidget(self.term_w)
        v.addWidget(self.pages, 1)
        right.addWidget(c, 1)
        self.resize(1280, 660)
        self.show_page(0)
        self.show_tag()

    def show_page(self, i):
        """0 = 进度，1 = R73 终端。终端第一次打开时才启动里面的连接程序。"""
        self.pages.setCurrentIndex(i)
        self.t_log.setChecked(i == 0); self.t_term.setChecked(i == 1)
        for b in (self.b_paste, self.b_copy, self.b_recon, self.l_term): b.setVisible(i == 1)
        if i == 1:
            if not self.term_w.running(): self.term_restart()
            self.term_w.setFocus()

    def term_restart(self):
        # R73 已经在跑就直接连；还没起来就用等待模式：等的时候显示启动日志，安卓就绪后自动进终端
        self.term_w.argv = self.term_cmd + ([] if r73_ports() else ['-w'])
        self.term_w.start()
        self.l_term.setText('滚轮翻看 · Ctrl+Shift+V 粘贴')
        self.term_w.setFocus()

    def term_copy(self):
        self.term_w.copy_all()
        self.l_term.setText('已复制全部输出')
        self.term_w.setFocus()

    def log(self, kind, text):
        self.q.put(('log', kind, text))

    def _log(self, kind, text):
        esc = (text.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;').replace(' ', '&nbsp;'))
        self.log_w.append('<span style="color:#596177">%s</span>&nbsp;&nbsp;<span style="color:%s">%s</span>'
                          % (time.strftime('%H:%M:%S'), LOGCOL.get(kind, LOGCOL['info']), esc))
        sb = self.log_w.verticalScrollBar()
        sb.setValue(sb.maximum())

    def show_tag(self):
        t = self.cb_tag.currentText().strip()
        d = dict(IMAGES).get(t)
        if d is None:
            d = '手动输入的标签' if self.image_ok(t)[0] else '没有这个镜像'
        self.l_tag.setText(d)

    @staticmethod
    def image_ok(t):
        if not re.fullmatch(r'[A-Za-z0-9_.]+', t or ''): return False, '镜像标签不对'
        if not os.path.isfile(os.path.join(W, 'initrd.cpio.gz.' + t)): return False, '本目录没有 initrd.cpio.gz.' + t
        if t.startswith('r73k') and not os.path.isfile(os.path.join(W, 'kimg', t + '.Image')):
            return False, '缺配套的内核文件 kimg/%s.Image' % t
        return True, ''

    def set_chips(self, items):
        while self.chips.count():
            it = self.chips.takeAt(0)
            if it.widget(): it.widget().deleteLater()
        for text, tone in items:
            l = lab(text, 'chip')
            l.setProperty('tone', tone or '')
            self.chips.addWidget(l)
        self.chips.addStretch(1)

    def update_ui(self):
        st, mode, run_tag = self.st, self.st['mode'], self.st.get('runner')
        stock, r73 = mode == 'stock', mode == 'r73'
        rooted = stock and st.get('U') == '0'
        col = {'stock': '#60a5fa', 'r73': '#4ade80', 'none': '#6b7388'}.get(mode, '#f5c56b')
        chips, info, bat, chg = [], '', None, ''
        if stock:
            title = '原厂系统'
            chips.append(('root 已获取', 'good') if rooted else ('没有 root', 'warn'))
            chips.append(('内核 ' + st.get('K', '?'), None))
            if st.get('WF') in ('0', '1'): chips.append(('Wi-Fi 开', None) if st['WF'] == '1' else ('Wi-Fi 关', 'warn'))
            bat, chg = st.get('bat'), st.get('chg', '')
        elif r73:
            title = 'R73 内核运行中'
            r = self.r73
            if r:
                chips.append(('内核 ' + r.get('K', '?'), 'good'))
                chips.append(('Arch 容器在运行', 'good') if r.get('C') == '1' else ('Arch 容器没启动', None))
                chips.append(('VR 桌面在运行', 'good') if r.get('V') == '1' else ('VR 桌面没启动', None))
                bat = int(r['B']) if r.get('B', '').isdigit() else None
                chg = {'Charging': '充电中', 'Discharging': '放电中', 'Full': '已充满'}.get(r.get('S'), '')
            else:
                info = '安卓还在启动，或串口暂时被占用……'
        elif mode == 'unauth':
            title, info = '头显未授权 USB 调试', '戴上头显，在弹出的“允许 USB 调试”上点允许。'
        elif mode == 'multi':
            title, info = '接了不止一台 Quest 3S', '只留一台再操作。'
        else:
            title, info = '没有连上头显', '可能是关机、没插线，或者正在切换内核的途中（切换时会断开一两分钟）。'
        self.l_mode.setText(title)
        self.l_mode.setStyleSheet('color: %s;' % col)
        self.dot.setStyleSheet('background: %s; border-radius: 7px;' % col)
        self.set_chips(chips)
        self.l_info.setText(info); self.l_info.setVisible(bool(info))
        self.l_bat.setVisible(bat is not None); self.bar_bat.setVisible(bat is not None)
        if bat is not None:
            self.l_bat.setText('电量 %d%%  %s' % (bat, chg))
            self.bar_bat.setValue(bat)
            self.bar_bat.setStyleSheet('QProgressBar::chunk { background: %s; border-radius: 3px; }'
                                       % ('#f87171' if bat < 15 else '#f5c56b' if bat < 30 else '#4ade80'))
        task = []
        if run_tag: task.append('切换任务在后台运行（镜像 %s）' % run_tag)
        if self.busy: task.append('正在执行：' + self.busy)
        self.l_task.setText('    '.join(task)); self.l_task.setVisible(bool(task))
        self.bar_busy.setVisible(bool(task))

        s1 = 'done' if rooted or r73 else 'active' if stock else ''
        s2 = 'done' if r73 else 'active' if rooted else ''
        for w, s, n in ((self.s1, s1, '1'), (self.s2, s2, '2')):
            w.setText('✓' if s == 'done' else n)
            restyle(w, state=s)
        restyle(self.s3, state='active' if r73 else '')

        free = self.busy is None
        ready = r73 and bool(self.r73)
        self.b_root.setEnabled(free and stock and not rooted and not run_tag)
        self.b_reboot.setEnabled(free and stock and not run_tag)
        self.b_wifi.setEnabled(free and stock and not run_tag and st.get('WF') == '0')
        self.b_switch.setEnabled(bool(free and rooted and not run_tag))
        self.b_stock.setEnabled(free and r73)
        for b in (self.b_arch, self.b_vr, self.b_vrstop): b.setEnabled(bool(free and ready))
        if bool(self.t_term.property('hot')) != ready: restyle(self.t_term, hot=ready)   # R73 可用时标签变绿
        self.l_root.setText('已经有 root 了' if rooted else '' if stock else '需要头显在原厂系统下')
        self.l_sw.setText('' if rooted or not stock else '先完成第一步')

    # ---------- 后台轮询 ----------
    def poll_loop(self):
        while True:
            try:
                st = probe(light=bool(runner()) or self.busy is not None)
                if st['mode'] == 'r73':
                    if not self.r73 and self.busy is None and time.time() >= self.r73_try:
                        self.r73_try = time.time() + 20
                        self.r73 = self.r73_info()
                else:
                    self.r73, self.r73_try = {}, 0
                self.q.put(('status', st))
                if st.get('runner'): self.tag, self.tail_until = st['runner'], time.time() + 30
                if self.tag and time.time() < self.tail_until: self.tail()
            except Exception as e:  # 轮询线程不能死
                self.log('dim', '检查状态时出错：%r' % e)
            time.sleep(4)

    @staticmethod
    def r73_info():
        c = ('echo K=$(uname -r); echo B=$(cat /sys/class/power_supply/battery/capacity); echo S=$(cat /sys/class/power_supply/battery/status); '
             'echo C=$(/data/local/Droidspaces/bin/droidspaces show 2>/dev/null | grep -cw arch); echo V=$(pidof waylandbridge | wc -w)')
        rc, out = run(['./r73_term.py', '-t', '12', '-c', c], 20)
        d = dict(re.findall(r'^(\w)=(.*)$', out, re.M))
        return d if 'K' in d and d['K'] else {}

    def tail(self):
        for path, tr in ((os.path.join(W, 'caps', 'boot_%s.txt' % self.tag), tr_boot),
                         (os.path.join(W, 'caps', '%s-1_run.log' % self.tag), tr_run)):
            try:
                size = os.path.getsize(path)
                key = (path, os.stat(path).st_ino)
            except OSError:
                continue
            if path not in self.offs:
                # 窗口打开时文件已经在了：没有任务在跑就不翻旧账
                self.offs[path] = (key, 0 if self.st.get('runner') or runner() else size)
            okey, off = self.offs[path]
            if okey != key or size < off: off = 0
            with open(path, 'rb') as f:
                f.seek(off)
                data = f.read()
            cut = data.rfind(b'\n') + 1
            self.offs[path] = (key, off + cut)
            for line in data[:cut].decode('utf-8', 'replace').replace('\r', '').splitlines():
                r = tr(line.strip())
                if r: self.log(*r)
                if AUTO_DESK and tr is tr_boot and 'ANDROID UP' in line: self.q.put(('auto',))

    def drain(self):
        try:
            while True:
                m = self.q.get_nowait()
                if m[0] == 'log':
                    self._log(m[1], m[2])
                elif m[0] == 'status':
                    old, prev = self.st['mode'], self.st
                    self.st = m[1]
                    if old == 'stock' and self.st['mode'] == 'stock':
                        # 交接途中只做最少的查询，电量和 Wi-Fi 沿用上一次查到的
                        for key in ('bat', 'chg', 'WF'):
                            if key not in self.st and key in prev: self.st[key] = prev[key]
                    if old != self.st['mode'] and self.st['mode'] in ('stock', 'r73'):
                        self._log('info', '头显现在在：' + ('原厂系统' if self.st['mode'] == 'stock' else 'R73 内核'))
                    self.update_ui()
                elif m[0] == 'done':
                    self.busy = None
                    self.update_ui()
                elif m[0] == 'auto':
                    self.auto_at = time.time()
        except queue.Empty:
            pass
        if self.auto_at and self.busy is None:
            if time.time() - self.auto_at > 600: self.auto_at = 0      # 等太久就算了
            elif self.st['mode'] == 'r73' and self.r73:
                self.auto_at = 0
                self.start('自动启动 Arch 桌面', self.act_auto)

    def refresh(self):
        self.r73, self.r73_try = {}, 0
        self._log('dim', '重新检查状态……')

    # ---------- 动作 ----------
    def start(self, name, fn, ask=None):
        if self.busy: return
        if ask and not confirm(self, name, ask): return
        self.show_page(0)
        self.busy = name
        self.update_ui()

        def work():
            try:
                fn()
            except Exception as e:
                self.log('err', '%s 出错：%r' % (name, e))
            self.q.put(('done',))
        threading.Thread(target=work, daemon=True).start()

    def stock_ser(self):
        st = probe(light=True)
        if st['mode'] != 'stock':
            self.log('err', '头显不在原厂系统下（或没连上），没有执行。')
            return None, st
        return st['ser'], st

    def act_root(self):
        ser, st = self.stock_ser()
        if not ser: return
        if st.get('U') == '0':
            self.log('ok', '已经有 root 了，不用再取。')
            return
        if runner():
            self.log('err', '切换任务还在运行，等它结束再取 root。')
            return
        if root_tool_running():
            self.log('err', 'root 工具已经有一个在运行，同一时间只能跑一个。')
            return
        told = False
        for _ in range(60):   # 刚开机的头一分钟成功率低，等开机满 60 秒
            s = probe(light=True)
            if s['mode'] != 'stock':
                self.log('err', '头显断开了，没有执行。')
                return
            if s.get('BC') == '1' and s.get('UP', '').isdigit() and int(s['UP']) >= 60: break
            if not told: self.log('info', '头显刚开机，等它稳定（开机满 60 秒）……'); told = True
            time.sleep(5)
        else:
            self.log('err', '等了 5 分钟头显还没开机完成，没有执行。')
            return
        self.log('info', '正在获取 root。请不要拔线，也不要操作头显……')
        t0 = time.time()
        p = subprocess.Popen(['bash', ROOT_TOOL], stdin=DEVNULL, stdout=DEVNULL, stderr=DEVNULL,
                             env=adb_env(ser), cwd=W, start_new_session=True)
        n = 0
        while p.poll() is None:
            time.sleep(1)
            n += 1
            if n % 30 == 0: self.log('dim', '还在进行，已用 %d 秒' % (time.time() - t0))
        uid = ''
        for _ in range(6):
            uid = adb_sh(ser, 'id -u')
            if uid: break
            time.sleep(3)
        if uid == '0':
            self.root_fail = 0
            self.log('ok', '获取 root 成功（用了 %d 秒）。现在可以做第二步。' % (time.time() - t0))
        else:
            self.root_fail += 1
            self.log('err', '这次没有取到 root（用了 %d 秒）。' % (time.time() - t0)
                     + ('可以再点一次。' if self.root_fail < 2 else '已经连续 %d 次不行：点“重启头显”，开机后过两三分钟再试。' % self.root_fail))

    def act_reboot(self):
        ser, _ = self.stock_ser()
        if not ser: return
        if root_tool_running() or runner():
            self.log('err', 'root 工具或切换任务正在运行，没有重启。')
            return
        run(['adb', 'reboot'], 15, adb_env(ser))
        self.root_fail = 0
        self.log('info', '已让头显重启，大约一分钟后回来。')

    def act_wifi(self):
        ser, _ = self.stock_ser()
        if not ser: return
        adb_sh(ser, 'cmd wifi set-wifi-enabled enabled', 15)
        time.sleep(2)
        self.log('info', 'Wi-Fi 现在是' + ('开' if adb_sh(ser, 'settings get global wifi_on') == '1' else '关') + '的。')

    def ask_switch(self):
        t = self.cb_tag.currentText().strip()
        ok, why = self.image_ok(t)
        if not ok:
            notify(self, '切换到 R73', why, True)
            return
        bat = self.st.get('bat')
        msg = ('把头显切换到 R73 内核（镜像 %s）？\n\n'
               '· 先把头显摘下来放好，过程中不要戴、不要拔线。\n'
               '· 头显屏幕会熄灭，USB 会断开一两分钟，然后安卓在新内核上重新启动。\n'
               '· Wi-Fi 会先被关掉，回到原厂系统后自动恢复。\n'
               '· 想回原厂系统时点“回到原厂系统”；头显关机再开机也会回到原厂系统。' % t)
        if bat is not None and bat < 30: msg += '\n\n注意：电量只有 %d%%，R73 下充电可能跟不上耗电。' % bat
        self.start('切换到 R73', lambda: self.act_switch(t), msg)

    def act_switch(self, t):
        ser, st = self.stock_ser()
        if not ser: return
        if runner():
            self.log('err', '已经有一个切换任务在运行。')
            return
        if root_tool_running():
            self.log('err', 'root 工具还在运行，等它结束。')
            return
        if st.get('U') != '0':
            self.log('err', '头显上还没有 root，先做第一步。')
            return
        m = re.search(r'level: *(\d+)', adb_sh(ser, 'dumpsys battery'))
        if not m:
            self.log('err', '读不到电量，没有切换。')
            return
        if int(m.group(1)) < MINBAT:
            self.log('err', '电量 %s%%，低于 %d%%，没有切换。先充电。' % (m.group(1), MINBAT))
            return
        if AUTO_DESK: self.push_boot(ser)
        for p in (os.path.join(W, 'caps', 'boot_%s.txt' % t), os.path.join(W, 'caps', '%s-1_run.log' % t)):
            self.offs.pop(p, None)
        env = dict(os.environ, HOLD=str(HOLD), REROOT='0')
        env.pop('ANDROID_SERIAL', None)   # next_run.sh 自己按型号找头显
        subprocess.Popen(['setsid', 'nohup', 'bash', './boot_r73.sh', t, '1'], stdin=DEVNULL, stdout=DEVNULL,
                         stderr=DEVNULL, env=env, cwd=W, start_new_session=True)
        self.tag, self.tail_until = t, time.time() + 60
        self.log('info', '切换任务已在后台启动（镜像 %s）。准备阶段约一分钟，进度会显示在这里。' % t)
        time.sleep(5)

    def push_boot(self, ser):
        """切换前把“开机自动接入桌面”用到的脚本更新到头显。失败不影响切换。"""
        H, names = '/data/local/tmp/awl-host/', ('vr-desk.sh', 'vr-kwin.sh', 'anland-rules.sh', 'anland-auto.sh', 'install-boot.sh')
        src = [os.path.join(W, 'vrdesk', n) for n in names]
        rc, _ = run(['adb', 'push'] + src + [H], 30, adb_env(ser))
        out = adb_sh(ser, 'sh %sinstall-boot.sh' % H, 15) if rc == 0 else ''
        if '已装好' in out: self.log('info', '开机自动接入 Arch 桌面：已设好')
        else: self.log('err', '开机自动接入的脚本没装上（不影响切换，进 R73 后由这个工具来启动）')

    def term(self, cmd, timeout):
        return run(['./r73_term.py', '-t', str(timeout), '-c', cmd], timeout + 15)

    def show_out(self, out):
        for l in out.splitlines():
            l = l.strip()
            if l and 'ttyname' not in l: self.log('dim', '  ' + l[:160])

    def act_stock(self):
        if not r73_ports():
            self.log('err', '头显不在 R73 下，没有执行。')
            return
        self.term('sync; echo 3 > /sys/module/quest_handoff/parameters/deadman; sleep 8', 15)
        self.log('info', '已通知 R73 重启。大约一分钟后头显回到原厂系统。')

    def act_arch(self):
        self.log('info', '正在启动 Arch 容器，约半分钟……')
        rc, out = self.term('sh /data/local/Droidspaces/arch-start.sh 2>&1 | tail -6', 150)
        self.show_out(out)
        rc2, o2 = self.term('/data/local/Droidspaces/bin/droidspaces show 2>/dev/null | grep -cw arch', 15)
        up = o2.strip().endswith('1')
        self.log('ok' if up else 'err', 'Arch 容器' + ('已在运行。' if up else '没有起来。'))
        self.r73 = {}; self.r73_try = 0

    def act_vr(self):
        self.log('info', '正在启动 VR 桌面，约一两分钟……')
        rc, out = self.term('sh /data/local/tmp/awl-host/vr-desk.sh start 2>&1 | tail -8', 170)
        self.show_out(out)
        up = '桌面已接进 questvr' in out
        self.log('ok' if up else 'err', '桌面已接进 questvr，戴上头显即可看到。' if up else 'questvr 没接上桌面，头显里会是棋盘格（上面是脚本最后几行输出）。')
        self.r73 = {}; self.r73_try = 0

    def act_auto(self):
        """安卓起来后：起 Arch 容器并把桌面接进 questvr。头显上的开机脚本也在做同一件事，两边用的是
        同一个脚本（vrdesk/anland-auto.sh），它自己会避免重复；这里等它做完并报告结果。"""
        self.log('info', '安卓已就绪：正在启动 Arch 容器并把桌面接进 questvr，约一两分钟……')
        rc, out = self.term('sh /data/local/tmp/awl-host/anland-auto.sh wait', 420)
        m = re.search(r'容器=(\d) 桌面=(\d) 接入=(\d+)', out)
        if not m:
            self.show_out(out)
            self.log('err', '自动启动没有给出结果，可以用“启动 Arch 容器”“启动 VR 桌面”手动来。')
        elif m.group(1) == '1' and m.group(2) == '1' and m.group(3) != '0':
            self.log('ok', 'Arch 桌面已接进 questvr，戴上头显即可看到。')
        elif m.group(1) != '1':
            self.log('err', 'Arch 容器没有起来。')
        else:
            self.log('err', '容器已启动，但 questvr 还没接上桌面（头显里会是棋盘格）。可以点“启动 VR 桌面”再试。')
        self.r73 = {}; self.r73_try = 0

    def act_vrstop(self):
        rc, out = self.term('sh /data/local/tmp/awl-host/vr-desk.sh stop 2>&1 | tail -3', 60)
        self.show_out(out)
        self.log('info', 'VR 桌面已停止。')
        self.r73 = {}; self.r73_try = 0

    def closeEvent(self, ev):
        if self.busy == '获取 root':
            if not confirm(self, '退出', '正在获取 root。关掉窗口不会中止它，但也看不到结果了。确定退出？'):
                ev.ignore()
                return
        elif runner():
            notify(self, '退出', '切换任务会继续在后台运行；再次打开本工具可以接着看进度。')
        self.term_w.stop()
        print(time.strftime('%F %T'), '窗口被关闭', flush=True)
        ev.accept()


def main():
    os.makedirs(os.path.join(W, 'caps'), exist_ok=True)
    lock = open(os.path.join(W, 'caps', '.kswitch.lock'), 'w')
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        sys.exit('内核切换工具已经开着一个了。')
    if '--fg' not in sys.argv and os.isatty(0):
        # 从终端里启动的：脱离终端运行，关掉终端不会把窗口一起带走；报错写进 caps/kswitch.log
        lock.close()
        with open(os.path.join(W, 'caps', 'kswitch.log'), 'a') as out:
            p = subprocess.Popen([sys.executable, '-X', 'faulthandler', os.path.realpath(__file__), '--fg'],
                                 stdin=DEVNULL, stdout=out, stderr=out, start_new_session=True)
        time.sleep(2)
        if p.poll(): sys.exit('启动失败，原因见 caps/kswitch.log')
        print('内核切换工具已打开（可以关掉这个终端）。')
        return
    print(time.strftime('%F %T'), '启动', os.getpid(), flush=True)
    for sig in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT):
        signal.signal(sig, lambda n, f: (print(time.strftime('%F %T'), '收到信号', n, '退出', flush=True), os._exit(1)))
    QtWidgets.QApplication.setAttribute(Qt.AA_EnableHighDpiScaling, True)
    app = QtWidgets.QApplication(sys.argv)
    app.setStyle('Fusion')
    font = QtGui.QFont('Noto Sans CJK SC')
    font.setStyleName('Regular')
    font.setPointSize(10)
    app.setFont(font)
    app.setStyleSheet(QSS)
    win = App()
    win.show()
    rc = app.exec_()
    lock.close()
    sys.exit(rc)


if __name__ == '__main__':
    main()
